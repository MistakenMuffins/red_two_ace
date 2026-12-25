// Screen warp (gfx/warp.cpp, E2b of thread "Add custom weapons", 2026-12-07): the picture bends round a spot, as
// light round the imploder's pull ("lens": the background squeezed into a ring round the middle) or pushed out by a
// passing shock wave ("shock": a ring of bent picture that travels with its radius).
//
// How: effect files' "warp" layers (effects.cpp) give their spots once per world pass (camera space, radius, strength);
// mark() (hle_SprayParticlesDraw, after the game's spray particles, before the bloom) queues them and puts the marker
// 0x7E000000 | kWarpMagic | n into the GX stream; at the marker the bridge (gx_bridge.cpp) projects them with the
// current projection and run() copies the picture so far (resolve_pass colour) and draws it back moved, only inside the
// warp circles (the rest of the screen is not touched). So the world, the weather and the effects bend; the cockpit
// and the HUD (drawn later) do not. At most 6 spots a pass (the strongest). Nothing runs without a warp layer playing.
// The same marker carries the heat haze over a custom level's water plane (terrain.set_look water_haze, 2026-12-16): a
// full-screen pass that reads the depth too, the picture shimmering by how much hot air just over the plane each pixel's
// line of sight crosses. Neither warps nor haze: no marker, nothing runs.
#pragma once
#include "../ctx.h"

#include <vector>

namespace rt::gfx::warp {

constexpr u32 kWarpMagic = 0x5C5330;  // (4 values; 0x5C5320-27 is terrain.h kPlanetMagic)
constexpr size_t kMaxSpots = 6;  // (Aurora carries at most 128 bytes with a custom draw)

struct Spot {
    float pos[3];          // camera space (the camera looks down -z)
    float radius = 100;    // world units
    float strength = 0.5;  // lens: how far in the picture is pulled (0..2; < 0 = a magnifying glass); shock: how far out
    int shape = 0;         // 0 lens, 1 shock
};

// game thread: this world pass's spots (effects.cpp draw); mark() queues them with the haze (terrain::waterHaze)
// and writes the marker (neither: nothing)
void set(std::vector<Spot>&& spots);
void mark();
// gx_bridge.cpp at the marker (a perspective view): queue entry n, projection p0..p3 (GX XF 0x1020..0x1023)
void run(u32 n, const float proj[4]);

}  // namespace rt::gfx::warp
