// The Custom Missions room's hooks and Lua requests, and the play modes (mission_select.h). The room itself is
// custom_missions_room.cpp.
#include "mission_select.h"

#include "coop.h"
#include "custom_missions_room.h"
#include "mission_grid.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "mod_ui.h"
#include "nav.h"
#include "runtime.h"

#include <algorithm>
#include <string>

namespace rt::missionsel {
namespace {

enum class Room { Off, Asked, In };
Room s_room = Room::Off;
std::string s_roomName;  // what it was opened as (requestRoom)
bool s_openRoom = false, s_ready = false;
int s_askedFrames = 0;
enum class Want { None, Launch, Leave };
Want s_want = Want::None;
int s_host = -1;

// play modes
constexpr gaddr::GameAddr kPad{0x7FDE97E0u};          // the pad block: +0 / +4 stick x / y, +0x20 pressed, +0x22 held (u16)
constexpr gaddr::GameAddr kGrid{0x7FDE6990u};         // 2 x 13 cells of 8 bytes, row stride 0x68: +0 state (3 playable), +4 level
constexpr gaddr::GameAddr kCursorCol{0x80096384u}, kCursorRow{0x80096388u};
constexpr u32 kPadA = 0x100, kPadL = 0x40, kPadR = 0x20;
// MissionSelectUpdate's own state (r13-0x4A04, s32): 0 = moving over the mission grid; after A it goes on to the
// craft select (other values). Only an A on the grid asks for a play mode: the craft select's A asked again (
// 2026-12-06)
constexpr gaddr::GameAddr kSelectState{0x8009639Cu};
// MissionSelectUpdate takes A on the grid only while this byte (r13-0x4A0C) is 0: it is set while the room / grid is
// still unfolding (the intro) or busy. A pick asked then held the A back mid-intro and the grid never finished
// unfolding, the letterbox bars stayed up (2026-12-06, the first entry only): only ask when the game would take it
constexpr gaddr::GameAddr kSelectBusy{0x80096394u};
std::vector<PlayMode> s_modes;
enum class Prompt { None, Waiting, Launch };
Prompt s_prompt = Prompt::None;
int s_pickLevel = -1;
bool s_pickNew = false;
int s_waitNoWindow = 0;  // (frames waiting with no mod window up)
std::string s_launchMode, s_activeMode;
bool s_launchSkip = false;

// the playable mission under the cursor: its level number, or -1
int cursorMission() {
    const s32 col = s32(rd32(kCursorCol));
    const u32 row = rd8(kCursorRow);
    if (col < 0 || col > 12 || row > 1) return -1;
    const u32 cell = kGrid + row * 0x68 + u32(col) * 8;
    if (rd32(cell) != 3) return -1;
    return int(rd8(cell + 4));
}

}  // namespace

std::string addMode(const PlayMode& m) {
    if (m.id.empty() || m.text.empty()) return "a mode needs id and text";
    for (PlayMode& o : s_modes)
        if (o.id == m.id) return o = m, "";
    if (s_modes.size() >= 6) return "6 play modes at most";
    s_modes.push_back(m);
    return "";
}
bool removeMode(const std::string& id) { return std::erase_if(s_modes, [&](const PlayMode& m) { return m.id == id; }) > 0; }
const std::vector<PlayMode>& modes() { return s_modes; }
void clearModes() {
    s_modes.clear();
    if (s_prompt == Prompt::Waiting) s_prompt = Prompt::None;  // (no one left to answer)
}
bool takePick(int& level) {
    if (!s_pickNew) return false;
    s_pickNew = false;
    level = s_pickLevel;
    return true;
}
bool prompting() { return s_prompt == Prompt::Waiting; }
std::string play(const std::string& mode) {
    if (s_prompt != Prompt::Waiting) return "no mission picked";
    bool skip = false;
    if (!mode.empty()) {
        const auto it = std::find_if(s_modes.begin(), s_modes.end(), [&](const PlayMode& m) { return m.id == mode; });
        if (it == s_modes.end()) return "no play mode \"" + mode + "\"";
        skip = !it->hangar;
    }
    s_launchMode = mode, s_launchSkip = skip;
    s_prompt = Prompt::Launch;
    return "";
}
void cancel() {
    if (s_prompt == Prompt::Waiting) s_prompt = Prompt::None;
}
const std::string& activeMode() { return s_activeMode; }

std::string requestRoom(const std::string& name) {
    const u32 mode = rd32(gaddr::kMainMode);
    if (mode != 6 && mode != 7) return "the custom missions room opens from the menus";
    if (s_room != Room::Off) return "the custom missions room is already open";
    s_room = Room::Asked;
    s_roomName = name;
    s_openRoom = true;
    s_askedFrames = 0;
    s_want = Want::None;
    nav::noteRoomOpen();  // (B in the room goes back to the menu page it was opened from)
    logf("missions", "custom missions room asked for");
    return "";
}
bool inRoom() { return s_room == Room::In; }
bool roomWanted() { return s_room != Room::Off; }
std::string roomName() { return s_roomName; }
bool takeRoomReady() {
    const bool r = s_ready;
    s_ready = false;
    return r;
}
bool takeOpenRoom() {
    const bool r = s_openRoom;
    s_openRoom = false;
    // (asked, but the room never came: the menus went elsewhere)
    if (s_room == Room::Asked && !r && ++s_askedFrames > 600) {
        logf("missions", "the custom missions room never opened; asking dropped");
        s_room = Room::Off;
    }
    return r;
}
std::string requestLaunch(int host) {
    if (s_room != Room::In) return "not in the custom missions room";
    if (s_want != Want::None || customroom::leaving()) return "the room is already leaving";
    if (host < 0 || host > 16) return "host level " + std::to_string(host) + " is not 0-16";
    s_host = host;
    s_want = Want::Launch;
    return "";
}
void armReturn() {
    if (s_room != Room::Off) return;
    s_room = Room::Asked;
    s_roomName.clear();
    s_askedFrames = 0;
    s_want = Want::None;
    logf("missions", "custom missions room asked for (back from a custom level)");
}
std::string requestLeave() {
    if (s_room != Room::In) return "not in the custom missions room";
    if (s_want != Want::None || customroom::leaving()) return "the room is already leaving";
    s_want = Want::Leave;
    return "";
}

}  // namespace rt::missionsel

namespace rt {
using namespace missionsel;

// MissionSelectInit 7FD7F9AC: the custom room builds its own room (no grid) instead of the game's. The game's own
// mission select gets the endless grid's list (mission_grid.h).
void hle_MissionSelectInit(Ctx& c) {
    s_activeMode.clear(), s_prompt = Prompt::None, s_pickNew = false;  // (back in a mission select: that mission is over)
    if (s_room != Room::Asked) {
        gfn::MissionSelectInit_orig(c);
        missiongrid::afterInit();
        return;
    }
    customroom::init(c);
    s_room = Room::In;
    s_ready = true;
    s_want = Want::None;
    logf("missions", "custom missions room open");
}

// MissionSelectUpdate 7FD806C0 (dt f1): the custom room runs its own update; Lua's launch / leave go first.
void hle_MissionSelectUpdate(Ctx& c) {
    if (s_room != Room::In) {
        if (s_prompt == Prompt::None && coop::watchSelect(c)) {  // (online: the host chooses)
            gfn::MissionSelectUpdate_orig(c);
            missiongrid::afterUpdate();
            return;
        }
        // play modes: A held back while Lua's prompt is up, then put back (with L+R for a no-hangar mode)
        const u32 pressed = rd16(kPad + 0x20), held = rd16(kPad + 0x22), sx = rd32(kPad), sy = rd32(kPad + 4);
        bool restore = false;
        if (s_prompt == Prompt::Waiting && s_modes.empty()) s_prompt = Prompt::None;
        // no window came up to answer (a Lua error in the prompt's window): give the pad back after half a second
        // instead of holding every button for good (2026-12-06)
        if (s_prompt == Prompt::Waiting && !s_pickNew && !modui::windowOpen()) {
            if (++s_waitNoWindow > 30) {
                s_prompt = Prompt::None;
                logf("missions", "mission %d: no play mode window opened; the pick is dropped", s_pickLevel);
            }
        } else s_waitNoWindow = 0;
        // A on a custom level's cell (mission_grid.h): the game launches it into its host (no play modes), through its
        // craft select and hangar, or straight in with L+R held
        missiongrid::Pick custom = missiongrid::Pick::None;
        if (s_prompt == Prompt::None && (pressed & kPadA) && rd32(kSelectState) == 0 && rd8(kSelectBusy) == 0)
            custom = missiongrid::pick();
        if (custom == missiongrid::Pick::Refused) {
            wr16(kPad + 0x20, pressed & ~kPadA);
            restore = true;
        } else if (custom == missiongrid::Pick::Launch || custom == missiongrid::Pick::LaunchStraight) {
            const u32 lr = custom == missiongrid::Pick::LaunchStraight ? (kPadL | kPadR) : 0;
            wr16(kPad + 0x20, kPadA), wr16(kPad + 0x22, lr), wr32(kPad, 0), wr32(kPad + 4, 0);
            restore = true;
            s_activeMode.clear();
        } else if (s_prompt == Prompt::Waiting) {
            wr16(kPad + 0x20, 0), wr16(kPad + 0x22, 0), wr32(kPad, 0), wr32(kPad + 4, 0);  // (the prompt has the pad)
            restore = true;
        } else if (s_prompt == Prompt::Launch) {
            wr16(kPad + 0x20, kPadA);
            wr16(kPad + 0x22, s_launchSkip ? (kPadL | kPadR) : 0);
            wr32(kPad, 0), wr32(kPad + 4, 0);
            restore = true;
            s_activeMode = s_launchMode;
            s_prompt = Prompt::None;
            logf("missions", "mission %d: %s%s", s_pickLevel, s_launchMode.empty() ? "play normal" : s_launchMode.c_str(),
                 s_launchSkip ? " (no hangar: L+R+A)" : "");
        } else if (!s_modes.empty() && (pressed & kPadA) && rd32(kSelectState) == 0 && rd8(kSelectBusy) == 0) {
            if (const int level = cursorMission(); level >= 0) {
                wr16(kPad + 0x20, pressed & ~kPadA);
                restore = true;
                s_prompt = Prompt::Waiting, s_pickLevel = level, s_pickNew = true;
                logf("missions", "mission %d picked: play modes asked", level);
            }
        }
        gfn::MissionSelectUpdate_orig(c);
        missiongrid::afterUpdate();
        if (restore) wr16(kPad + 0x20, pressed), wr16(kPad + 0x22, held), wr32(kPad, sx), wr32(kPad + 4, sy);
        return;
    }
    if (s_want != Want::None && !customroom::leaving()) {
        const bool launch = s_want == Want::Launch;
        customroom::leave(c, launch, s_host);
    }
    s_want = Want::None;
    customroom::update(c);
}

// MissionSelectExit 7FD80300: the custom room deletes its own room.
void hle_MissionSelectExit(Ctx& c) {
    if (s_room == Room::Off) {
        missiongrid::beforeExit();
        gfn::MissionSelectExit_orig(c);
        return;
    }
    if (s_room == Room::In) {
        const bool launched = customroom::leaving() && rd32(gaddr::kMainMode) == 3;
        // Back to the front end: the main menu opens straight away. The screen byte still says 27 (Select Mission),
        // and TitleObjectsCreate 0x7FD6942C turns 27 into save select (23). Going on from there to the main menu
        // mid-unfold left the save screen's backdrop (its medallions and picture frame) on the menu's other page,
        // showing through every later transition (2026-12-03). 4 = the main menu, as custom_level.cpp's QUIT.
        // Then on to the menu page the room was opened from (nav.h), if it was not the main menu.
        if (!launched) wr8(gaddr::kScreenByte, 4), nav::leaveRoom();
        customroom::exit(c);
    }
    s_room = Room::Off;
    s_want = Want::None;
    logf("missions", "custom missions room closed");
}

}  // namespace rt
