// The placed objects' 3D sounds in a custom level (2026-12-08 19:24 UTC: "anyway to volume limit, the ties are
// much louder then most other objects": 20 TIEs, 20 engine loops on top of each other).
// - Engine loops (MusyX emitters started through 0x800221D8, play_mode.cpp hle SndEmitterAddEx) of placed objects are
//   grouped by the sound (the owner's class and where the emitter sits in it: every TIE's engine is one group); only
//   the 3 nearest the camera of a group play, the rest fade to silence over 0.3 s, picked again 4 times a second.
// - Every 3D sound of a placed object is scaled by its VOLUME (EDIT STATS "Volume", 0..200 %: objects::soundVolume)
//   and by its flight group controller's VOLUME (groupctl::volumeOfId).
// Original missions are untouched (only while a custom level runs). Game thread (the hle hooks).
#pragma once
#include "ctx.h"

namespace rt::sndlimit {
// SndEmitterAddEx? 0x80021F30: emitter em, its position (guest pointer), the caller (lr: an engine loop's wrapper),
// its max / min volume (0..127, scaled here)
void added(u32 em, u32 posPtr, u32 lr, u32& maxVol, u32& minVol);
// SndEmitterUpdate? 0x80021DDC: emitter em, its position, its volume (0..127, scaled here)
void update(u32 em, u32 posPtr, u32& vol);
}  // namespace rt::sndlimit
