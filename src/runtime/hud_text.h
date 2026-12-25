// The game's own mission texts for Lua mods (hud_text.cpp): the big centre text a mission script shows with A03
// ("GET READY!", "WAVE 12") and the counter line of A04 ("WAVES DESTROYED: 12"), in the game's font, colour and
// fades. See API\LUA-API.md "Mission texts (announcer)" and API\research\endurance\ENDURANCE.md.
//   hud.announce(text [, secs])           centre text for secs (default 2); table form {text | key, secs, size, voice}
//   hud.close_announce()                  fades it out now
//   hud.counter(text)                     the counter line (stays until closed; call again to change the words);
//                                         table form {text | key, counter}
//   hud.close_counter()
// The announcer's voice: voice.play(id) (lua_voice.cpp), or announce{..., voice = id}.
//
// How: ScriptTextCenterShow? 7FCFF1F8 / ScriptTextCounterShow? 7FCFEFC0 (r3 the script text object at HUD
// 0x7FDF6310 + 0xBB8, r4 a script op record) are called as the game's A03 / A04 ops call them, with a record of ours.
// Both look their words up as "InGame/<key>" (TextLookup 7FD58DD8 / TextFind 7FD58D18): for a mod's own words the
// game's text list is swapped for one holding our entry (port arena +0x7C400, as custom_level.cpp's objectives) for
// that one call. Lua calls are queued and run by frame().
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::lua::hudtext {
// Adds hud.announce / close_announce / counter / close_counter to the `hud` table (lua_core.cpp start)
void bind(sol::state& lua);
// Drops what is queued (lua_core.cpp reload)
void reset();
// Guest thread, once a frame (lua_update.cpp): shows / closes what Lua asked for, in a mission
void frame(Ctx& c, bool inMission);
}  // namespace rt::lua::hudtext
