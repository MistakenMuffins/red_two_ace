// player.set_team("imperial" | "rebel") / player.get_team(): the player's side, the game's own way.
//
// How the game does it (decoded 2026-12-12, API\research\decode-1212\DECODE-1212.md item 52): there is no
// side switch. Each player craft config has a team at +8 (PLAYERconfigEntry::ctor 7FC2F1F8 sets 1; the TIE,
// Vader TIE and shuttle configs' Init set 2 on levels 16 / 17). PLAYERcraft::BaseInit? 7FC2FC6C copies it to the
// craft's +8 and tags the craft 0x19 (rebel) or 0x1C (imperial) with ObjectTagAdd? 7FC0D8C8, keeping the entry
// at +0x394; the scene enter / leave code (7FC347D4 / PlayerCraftSceneLeave? 7FC3491C) takes the tag off and
// puts it back from the config's team. The AI picks its targets by these tags (AiTargetsFromConfig? 7FCDDA74).
//
// So set_team writes the team to the craft (+8) and its config (+8: respawns and scene exits keep it), then
// swaps the tag: ObjectTagRemove? 7FC0DB7C(craft, old) and ObjectTagAdd?(craft, new) -> +0x394.
// The configs are made again when a level loads, so the side lasts until the level ends.
// Not changed: missile homing kind and wingman chatter (IsEmpireLevel? 7FC62748: levels 16 / 17 only).
//
// Radar colours: they don't follow the team. Each object gets a radar tag from its level record's kind
// (AiTeamSetup? 7FCDC3BC, ObjectSetRadarKind? 7FCDC6A0 for scripts): kind 0 -> tag 0x26, 1 -> 0x25, 2 -> 0x27,
// 3 -> 0x28 (not drawn), kept at +0xF8. The radar (RadarBlipsGather? 7FCD4A2C / RadarDraw 7FCD4E34) walks the
// tag groups in the table 0x8005D0D8 {-, 0x27, 0x25, 0x26} and colours them from 0x8005D0F8 (solid) / 0x8005D118
// (faded): colour 0 red FF5032 (tag 0x26), 1 green 64FF64 (0x25), 2 blue 0C11EF (0x27), 3 orange FF431D (the
// target). No code swaps them by level, so the Vader levels must mark the Rebels kind 0 in their records. So frame() swaps the red and
// green colours while the player's team is the other side from the level's own (team 2 outside levels 16 / 17,
// team 1 on them): every object, waves spawned later too, shows the right way round. Put back outside missions.
#include "player_team.h"

#include "control.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <tuple>

namespace rt::lua::playerteam {
namespace {

constexpr u32 kTagRebel = 0x19, kTagImperial = 0x1C;
// the radar's colours: solid then faded, red (colour 0) and green (colour 1)
constexpr gaddr::GameAddr kRadarSolid{0x8005D0F8u}, kRadarFaded{0x8005D118u};
constexpr u32 kRed = 0xFF5032FF, kGreen = 0x64FF64FF, kRedFaded = 0xFF503280, kGreenFaded = 0x64FF6480;

// red and green the game's way round (swapped false) or the other way; only over the game's own values
void radarSwap(bool swapped) {
    const u32 want0 = swapped ? kGreen : kRed, want1 = swapped ? kRed : kGreen;
    const u32 now0 = peekGuest32(kRadarSolid), now1 = peekGuest32(kRadarSolid + 4);
    if (now0 == want0 && now1 == want1) return;
    if (!((now0 == kRed && now1 == kGreen) || (now0 == kGreen && now1 == kRed))) return;  // not ours to touch
    wr32(kRadarSolid, want0), wr32(kRadarSolid + 4, want1);
    wr32(kRadarFaded, swapped ? kGreenFaded : kRedFaded), wr32(kRadarFaded + 4, swapped ? kRedFaded : kGreenFaded);
}


u32 craftNow() {
    const u32 c = pk32(gaddr::kPlayer);
    return guestPtr(c) ? c : 0;
}

const char* teamName(u32 t) { return t == 1 ? "rebel" : t == 2 ? "imperial" : t == 3 ? "neutral" : "unknown"; }


}  // namespace

std::string setTeam(u32 team) {
    if (team != 1 && team != 2) return "side must be rebel (1) or imperial (2)";
    const u32 craft = craftNow();
    if (!craft) return "not in a mission";
    const u32 cfg = pk32(craft + 0x37C);
    if (!guestPtr(cfg)) return "the craft has no config yet";
    const u32 newTag = team == 1 ? kTagRebel : kTagImperial;
    const u32 oldTag = team == 1 ? kTagImperial : kTagRebel;
    wr32(craft + 8, team);
    wr32(cfg + 8, team);
    // (Lua and the custom level both run on the game thread: curCtx() is it)
    Ctx& c = curCtx();
    if (::rt::control::guestCall(c, gfn::ObjectHasTag, craft, oldTag) & 0xFF) ::rt::control::guestCall(c, gfn::ObjectTagRemove, craft, oldTag);
    if (!(::rt::control::guestCall(c, gfn::ObjectHasTag, craft, newTag) & 0xFF))
        wr32(craft + 0x394, ::rt::control::guestCall(c, gfn::ObjectTagAdd, craft, newTag));
    return "";
}

u32 team() {
    const u32 craft = craftNow();
    return craft ? pk32(craft + 8) : 0;
}

void frame(bool inMission) {
    if (!inMission) return radarSwap(false);
    const u32 craft = craftNow();
    if (!craft) return;  // (between lives: as it was)
    const u32 team = pk32(craft + 8), level = pk32(gaddr::kCurrentLevel);
    const bool empireLevel = level == 16 || level == 17;
    if (team == 1 || team == 2) radarSwap((team == 2) != empireLevel);
}

void bind(sol::state& lua) {
    sol::object po = lua["player"];
    sol::table player = po.is<sol::table>() ? po.as<sol::table>() : lua.create_named_table("player");

    // player.get_team(): "rebel", "imperial", "neutral", or nil when not flying
    player["get_team"] = [](sol::this_state ts) -> sol::object {
        const u32 craft = craftNow();
        if (!craft) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, teamName(pk32(craft + 8)));
    };

    // player.set_team(side): side "imperial" / "empire" / 2 or "rebel" / 1. true, or false and why
    player["set_team"] = [](sol::object side) -> std::tuple<bool, std::string> {
        u32 team = 0;
        if (side.is<double>()) {
            const double v = side.as<double>();
            team = v == 1 ? 1 : v == 2 ? 2 : 0;
        } else if (side.is<std::string>()) {
            std::string s = side.as<std::string>();
            std::transform(s.begin(), s.end(), s.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
            team = (s == "rebel" || s == "rebels") ? 1 : (s == "imperial" || s == "empire") ? 2 : 0;
        }
        if (!team) return {false, "side must be \"imperial\" or \"rebel\" (or 2 / 1)"};
        if (const std::string why = setTeam(team); !why.empty()) return {false, why};
        log("player.set_team: %s (by %s)", teamName(team), modName(currentMod()));
        return {true, ""};
    };
}

}  // namespace rt::lua::playerteam
