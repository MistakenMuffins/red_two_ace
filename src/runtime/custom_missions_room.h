// The Custom Missions room (custom_missions_room.cpp): a copy of the game's mission select room (the briefing room,
// main loop mode 2) with all of the mission grid taken out. It is the game's MissionSelectInit 7FD7F9AC,
// MissionSelectUpdate 7FD806C0 and MissionSelectExit 7FD80300 rewritten in C++, keeping only the room:
//   kept:    the render target the room is drawn into (MissionSelectDraw copies it to the screen), the camera's
//            field of view, the room's models (rbr_quat), the pilots, the camera flight (rbr_cam0, looped), the
//            light fade, the music and the two ambient sound loops, and the fade to black when leaving.
//   removed: the grid (cells, save masks, cursor), the 6 picture panels and level video, the fonts and the 9
//            texts (mission name, "select mission", craft, cost, hints), the button and medal sprites, the craft
//            wireframes and the craft choice, the briefing voice, the controller input.
// The room loop itself (MissionSelectMode 7FC007A8, MissionSelectFrame 7FC01F2C) and MissionSelectDraw 7FD81AA0
// are the game's: they hold no grid code. mission_select.cpp's hooks send the three calls here when the room
// was opened from CUSTOM MISSIONS; the game's own mission select still runs the game's functions.
// Decoded 2026-12-02 (thread "Let mods add missions to mission select"); notes API\research\mission-select.
//
// Threads: the game's thread.
#pragma once

namespace rt {
struct Ctx;
}

namespace rt::customroom {
// In place of MissionSelectInit: builds the room
void init(Ctx& c);
// In place of MissionSelectUpdate (dt in f1): animates the room; when leaving, fades out and ends the room loop
void update(Ctx& c);
// In place of MissionSelectExit: deletes the room
void exit(Ctx& c);
// Start leaving: launch = into level `host` (main loop mode 3, no hangar), else back to the front end
void leave(Ctx& c, bool launch, int host);
// Leaving (from leave() until exit())
bool leaving();
}  // namespace rt::customroom
