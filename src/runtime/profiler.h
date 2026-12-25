// The stall reports' host stack sampling (profiler.cpp). Windows only.
#pragma once
#include "ctx.h"

namespace rt::prof {
#ifdef _WIN32
// true on a thread walking another thread's stack right now: a fault in guest memory there (a frame that is not a frame)
// ends the walk (its own __try), not the game (memory.cpp)
bool unwinding();
#else
// PORT: no host stack samples outside Windows
#endif
}  // namespace rt::prof
