// Bloom (gfx/bloom.cpp, Aurora patch 0041): the light of glow masks (gfx/glow.h) spreads into a soft
// halo round the lit spots, so Home One's windows shine instead of only being bright.
//
// How: glow-masked draws write their light (unclamped, faded by fog) into Aurora's glow target, an
// RGBA16F colour attachment next to the scene colour; opaque draws clear it behind them, so ships
// in front hide the glow. Once per world pass, after the models and the weather (hle
// SprayParticlesDraw, the marker kBloomMagic in the GX stream) and before effects, cockpit and HUD,
// the glow target is copied (resolve_pass glow), blurred on the GPU (compute: 13-tap downsamples to
// 1/64 size, tent upsamples back to half size) and added onto the picture.
//
// Only while glow masks exist and are on (glow::any()): until then Aurora gets no glow target and
// nothing changes. Needs MSAA off (Aurora's extra targets are single-sampled). The first frame that
// asks turns the target on from the next frame on (pipelines rebuild once for the new target).
//
// graphics.json: "bloom": true / false, "bloom_strength": 0..8 (default 1). Lua: glow.bloom([s]).
// Doc: API\research\glow\GLOW.md "Bloom".
#pragma once
#include "../ctx.h"

namespace rt::gfx::bloom {

constexpr u32 kBloomMagic = 0x5C52F0;  // the marker: 0x7E000000 | kBloomMagic (one value; 0x5C52E0-E7 is terrain.h kTerrainMagic)

void mark();  // game thread, once per world pass (hle_SprayParticlesDraw): marker into the GX stream
void run();   // gx_bridge.cpp at the marker: copy the glow target, blur it, add it to the picture

// Strength: graphics.json bloom_strength unless Lua set one (glow.bloom); < 0 = back to the file's
float strength();
void setStrength(double s);

}  // namespace rt::gfx::bloom
