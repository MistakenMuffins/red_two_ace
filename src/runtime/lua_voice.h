// Voice lines for Lua mods (lua_voice.cpp): when a radio / cutscene / commentary line starts and stops, for
// subtitles. See API\LUA-API.md "Voice lines" and API\research\sounds\VOICE-LINES.md.
//   events.on("voice_start", function(id, info) end)  a line starts playing (id = the script id, as r2scripts'
//                                                      "voice N"; info = {category = 0-6, kind = "cutscene", ...})
//   events.on("voice_end", function(id) end)          that line stopped (finished, cut off or the mission ended)
//   voice.playing()                                   the id playing now, or nil
//   voice.play(id)                                    queues a line (as a script's "voice N"), in a mission
//   voice.kind(category)                              "script", "pilot", "wingman_hit", "cutscene", "sequence",
//                                                     "wingmen", "commentary"
//
// How: the game plays one line at a time. VoiceUpdate 7FD52054 takes the next queued line and starts it with
// VoiceStart 7FD521EC (entry r3, r4, category r5 -> handle, -1 = refused; entries above 0xF6A never play), and
// keeps that handle at voice manager 0x7FE1C1D8 + 0x110 until the line ends (-1 then). VoiceStart is hooked
// (hooks.txt) to learn the id; frame() watches the handle for the end. Lua is only called from frame().
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::voice {
// Adds the voice table (lua_core.cpp start)
void bind(sol::state& lua);
// Drops the handlers (lua_core.cpp reload, before the state goes)
void reset();
// events.on names handled here ("voice_start", "voice_end")
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
// Guest thread, once a frame (lua_update.cpp, menus and missions): hands the started / ended lines to Lua
void frame(Ctx& c, bool inMission);
// Queues a voice line by its script id (1 - 3947) as voice.play does; played by frame() in a mission (cutscene.cpp:
// the graph's VOICE)
void queue(u32 id);

// ---- for tools (the subtitle editor, a developer tool; any thread may call these) ----
// Plays a line now: the voice queue is emptied and both channels stopped, then the line is queued (category 0, so the
// subtitles mod shows it as radio). Done by frame() at the next game frame, only in a mission.
void playNow(u32 id);
// Stops what is playing and empties the queue (frame(), in a mission).
void stopNow();
// The id playing now (0: none) and whether frame() last ran in a mission (voice lines only play there).
u32 nowPlaying();
bool inMission();
// The last line that ended and how many real seconds it was heard (0 / 0 before any). A line cut off by another has
// its cut length.
void lastHeard(u32& id, double& secs);
}  // namespace rt::lua::voice
