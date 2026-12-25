// Sound effects for Lua (2026-12-19, the Sound Namer sample mod): which sound plays, and the names the SOUND BROWSER
// shows.
//
// The game starts its sound effects through four functions, all hooked (object_track.cpp):
//   SfxPlay 7FD5123C (sound r3, volume r4)          2D: the menus, the hangar beds, cockpit copies   -> how "2d"
//   SoundPlay 7FD512F8 (sound r3, matrix r4)        3D at a matrix (place at +0x24)                  -> how "3d"
//   SoundPlayAt 7FD4EA9C (sound r3, ...)            positional (bolt ground hits)                    -> how "at"
//   SoundEmitterStart 7FD4DFC8 (emitter r3, id r4)  every looped sound (engines, AI loops, hangars);
//                                                   counted only when it starts (emitter +0x54 & 4 clear) -> how "loop"
// The sinks the sound catalog lists (ExplosionSound?, HitSound?, SoundPlayByDistance? ...) end in one of these.
//
// Lua (sfx table):
//   events.on("sfx", function(e) end)   e = {id, how, x, y, z (3d only), from (the caller's address)}: each sound (1 and up) that
//                                       started, handed over at the next frame (at most 64 a frame). With no
//                                       handler the hooks only test one flag.
//   sfx.get_name(id)                    -> name, category (the SOUND BROWSER's: game_constants.h kSoundNames, or a
//                                       sfx.set_name), nil when the id has none
//   sfx.set_name(id, name [, category]) the browser shows that name (opened from then on) until the mods reload;
//                                       name "" gives the built-in one back
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::sfxevent {
// The play hooks, before the game's body (guest thread). how: 0 2d, 1 3d (matrix: its place at +0x24), 2 at, 3 loop
void note(u32 id, int how, u32 matrix, u32 from);
// Game thread, once a frame (lua_update.cpp): hands the noted sounds to "sfx"
void frame();
}  // namespace rt::sfxevent

namespace rt::lua::sfxevent {
bool isEvent(const std::string& name);
void addEvent(const std::string& name, const Callback& fn);
void bind(sol::state& lua);  // sfx.get_name / set_name (after the sfx table is made)
void reset();
}  // namespace rt::lua::sfxevent
