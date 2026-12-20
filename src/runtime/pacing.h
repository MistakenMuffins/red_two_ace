// Frame pacing: retraces at an exact rate, in step with the display under V-Sync, and frame steps
// without the timer's jitter (pacing.cpp).
#pragma once
#include "runtime.h"

#include <string>

namespace rt::pacing {

// hw.cpp onVi (game thread): when the next retrace is due, the current one having come at `now`
// (time base ticks) with the emulated rate `hz`
u64 nextRetrace(u64 now, double hz);
// hle_game.cpp: the seconds a frame advances the game by, `real` having passed since the one before
double frameStep(double real, double hz);
// the session log's perf line: how even the frames were since the last call
std::string perfText();

}  // namespace rt::pacing
