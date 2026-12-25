#pragma once
// Sound with no memory limit (2026-12-02, plan "Sound and music: no memory limit").
//
// The game loads only the sounds a level plans to use: a fixed boot set, then per level the songs
// its script cues and the sound groups of its planned crafts and effects, all into the GameCube's
// 16 MiB of ARAM. A song that is not loaded stays silent (SongStart? 0x7FD4B190 finds nothing),
// a craft whose group is not loaded has no sounds. On the PC everything stays loaded instead:
//   - every sample goes to the sample memory: host ARAM above the game's 16 MiB (hw.cpp), with no
//     fixed size (reserved up front, committed as samples arrive), which the DSP plays from;
//   - at boot every sound project (39), every sound group (125) and every song (124) is loaded
//     straight from the disc's audio/data and kept: songs as resident (flag 0) in the game's song table;
//   - the level, Music Hall and level-end sound loads / unloads do nothing (all is already there).
// If the boot load fails (no disc data), the game's own loading runs as before.
#include "ctx.h"

namespace rt::soundmem {

bool resident();          // everything was loaded at boot (the level loads are skipped)
u32 sampleBytes();        // bytes of samples in the sample memory
void allowSong(u32 group, u32 song);  // a mod starts this song (any song; the game's own requests
                                       // only reach the songs its own loading would have loaded)
}  // namespace rt::soundmem

namespace rt::state {
struct Writer;
struct Reader;
}  // namespace rt::state
namespace rt::soundmem {
// save states: which songs the game may start (the level's, the Music Hall, the mod's); the sample
// memory itself is in the ARAM (hw.cpp)
void saveState(state::Writer& w);
void loadState(state::Reader& r);

}  // namespace rt::soundmem
