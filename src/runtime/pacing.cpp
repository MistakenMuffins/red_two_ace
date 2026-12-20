// Frame pacing (issue #105: at 120 fps with V-Sync on a 120 Hz display motion was smooth for ten
// seconds, then uneven for ten, over and over). Three things made it so:
//  - The retrace timer left out the time a late retrace lost, so the game ran a hair slower than the
//    display (119.95 against 120.00 in the reporter's recording: frames shown twice in bursts
//    18.6 s apart, each time the two drifted past one another). Retraces now keep a grid: a
//    late one is made up for over the next few, none closer to the one before than 7/8 of a period
//    (back to back ones hung the game's screen changes).
//  - Under V-Sync nothing kept frames clear of the moment the display takes one: near it, a frame a
//    little late missed its refresh and the next one shared its own. On Windows a thread now waits for
//    the display's vertical blanks; the grid runs at their exact rate, slowly shifted so that frames
//    are handed over a quarter of a period after one, the rest being the GPU's.
//  - Above 60 fps a frame advances the game by the real time since the one before, the timer's and
//    the host's jitter included, while the display shows frames evenly. While the game holds its
//    rate, steps are now whole periods, what real time is ahead or behind spread over the next
//    frames, so the game's speed stays real time's.
#include "pacing.h"

#include "settings.h"

#include <aurora/aurora.h>
#include <aurora/gfx.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_video.h>
#include <thread>
#endif

namespace rt::pacing {
namespace {

constexpr double kTarget = 0.25;  // where in a refresh frames should be handed over

// the display's vertical blanks: the last one (time base ticks) and their period; 0 unknown
std::mutex s_mu;
double s_blank = 0.0, s_blankPeriod = 0.0;
s64 s_blankIndex = 0;  // the last one's number
// presents against them: the mean phase as a vector, and counts for the log
double s_phaseX = 0.0, s_phaseY = 0.0;
int s_phaseCount = 0;
s64 s_lastRefresh = 0;
int s_every = 1;  // refreshes a frame stays up (60 fps at 120 Hz: 2); 0: not in step
u32 s_repeated = 0, s_doubled = 0;

// R2_PACE_DUMP=<s> (tests): from then on, for 3 s, the times (ms) of every retrace, frame step and present
struct Event {
    char what;
    double ms;
};
std::vector<Event> s_dump;
double s_dumpFrom = getenv("R2_PACE_DUMP") ? atof(getenv("R2_PACE_DUMP")) * 1000.0 : -1.0;
void note(char what) {  // s_mu held
    if (s_dumpFrom < 0) return;
    const double ms = double(tbNow()) * 1000.0 / double(kTbClock);
    if (ms < s_dumpFrom) return;
    if (ms < s_dumpFrom + 3000.0) {
        s_dump.push_back({what, ms});
        return;
    }
    s_dumpFrom = -1.0;
    std::string line;
    for (const Event& e : s_dump) {
        char b[24];
        snprintf(b, sizeof b, " %c%.2f", e.what, e.ms);
        line += b;
        if (line.size() > 900) logf("pace", "%s", line.c_str()), line.clear();
    }
    logf("pace", "%s", line.c_str());
}

// Aurora's render worker, right before it presents a frame of the game
void onPresent() {
    const double t = double(tbNow());
    std::lock_guard lk(s_mu);
    note('p');
    if (s_blankPeriod <= 0.0) return;
    const double at = (t - s_blank) / s_blankPeriod, refresh = std::floor(at), phase = (at - refresh) * 6.283185307179586;
    s_phaseX += (std::cos(phase) - s_phaseX) * 0.1;
    s_phaseY += (std::sin(phase) - s_phaseY) * 0.1;
    s_phaseCount++;
    const s64 n = s_blankIndex + s64(refresh);
    if (s_lastRefresh && s_every > 0) {
        const s64 gap = n - s_lastRefresh;
        if (gap > s_every && gap < 30) s_repeated++;
        else if (gap >= 0 && gap < s_every) s_doubled++;
    }
    s_lastRefresh = n;
}

#ifdef _WIN32
// D3DKMT (gdi32): the one wait for a display's vertical blank that needs no graphics device
struct OpenFromHdc {
    HDC hdc;
    UINT adapter;
    LUID luid;
    UINT source;
};
struct WaitBlank {
    UINT adapter, device, source;
};
struct CloseAdapter {
    UINT adapter;
};
std::atomic<HWND> s_window{nullptr};

void blankThread() {
    const HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    const auto open = gdi ? reinterpret_cast<LONG(WINAPI*)(OpenFromHdc*)>(GetProcAddress(gdi, "D3DKMTOpenAdapterFromHdc")) : nullptr;
    const auto wait = gdi ? reinterpret_cast<LONG(WINAPI*)(const WaitBlank*)>(GetProcAddress(gdi, "D3DKMTWaitForVerticalBlankEvent")) : nullptr;
    const auto close = gdi ? reinterpret_cast<LONG(WINAPI*)(const CloseAdapter*)>(GetProcAddress(gdi, "D3DKMTCloseAdapter")) : nullptr;
    if (!open || !wait || !close) return;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    for (;;) {
        const HWND window = s_window.load();
        if (!window) {
            Sleep(250);
            continue;
        }
        const HMONITOR monitor = MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST);
        MONITORINFOEXW info{};
        info.cbSize = sizeof info;
        OpenFromHdc a{};
        if (monitor && GetMonitorInfoW(monitor, &info)) a.hdc = CreateDCW(nullptr, info.szDevice, nullptr, nullptr);
        const bool opened = a.hdc && open(&a) == 0;
        if (a.hdc) DeleteDC(a.hdc);
        if (!opened) {
            Sleep(1000);
            continue;
        }
        const WaitBlank w{a.adapter, 0, a.source};
        double first = 0.0, blank = 0.0, period = 0.0;
        int count = 0, bad = 0;
        s64 index = 0;
        u64 checked = tbNow();
        for (;;) {
            if (wait(&w) != 0) {
                Sleep(100);
                break;
            }
            const u64 now = tbNow();
            const double t = double(now);
            if (now - checked > kTbClock) {  // the window on another display, V-Sync off
                checked = now;
                if (s_window.load() != window || MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) != monitor) break;
            }
            if (period <= 0.0) {  // the period to start with: the mean of 32 blanks
                if (!count++) first = t;
                else if (count > 32) period = (t - first) / double(count - 1), blank = t, count = 0;
                continue;
            }
            const double n = std::round((t - blank) / period);
            if (n < 1.0) continue;
            const double off = (t - blank) - n * period;
            blank += n * period;
            index += s64(n);
            if (std::abs(off) < 0.06 * period) {  // (a late wake says nothing about the display)
                blank += off * 0.05;
                period += off / n * 0.0005;
                bad = 0;
                count++;
            } else if (++bad > 30) {  // a new mode, or a variable refresh rate: start over
                period = 0.0, count = 0, bad = 0;
                std::lock_guard lk(s_mu);
                s_blankPeriod = 0.0;
                continue;
            }
            if (count > 60) {
                std::lock_guard lk(s_mu);
                s_blank = blank, s_blankPeriod = period, s_blankIndex = index;
            }
        }
        {
            std::lock_guard lk(s_mu);
            s_blankPeriod = 0.0;
        }
        const CloseAdapter c{a.adapter};
        close(&c);
    }
}

void watchDisplay(bool on) {
    static bool started = false;
    HWND h = nullptr;
    if (on)
        if (SDL_Window* win = aurora_get_window())
            h = static_cast<HWND>(SDL_GetPointerProperty(SDL_GetWindowProperties(win), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr));
    s_window.store(h);
    if (h && !started) {
        started = true;
        aurora_set_present_callback(onPresent);
        std::thread(blankThread).detach();
    }
}
#else
void watchDisplay(bool) {}  // (no such wait without a device: the grid and the steps alone)
#endif

double s_grid = 0.0;         // when the current retrace should have come
double s_stepPeriod = 0.0;   // seconds between retraces as they are scheduled
bool s_locked = false;
// for the log: the spread of the real frame times and of the steps given
double s_rawSq = 0.0, s_stepSq = 0.0;
u32 s_steps = 0, s_even = 0;

double jitterTest() {  // R2_PACE_JITTER=<ms> (tests): every third retrace up to that much late
    static const double ms = getenv("R2_PACE_JITTER") ? atof(getenv("R2_PACE_JITTER")) : 0.0;
    return ms;
}

// R2_PACE_OLD=1 (tests): as up to 1.5.4 - the next period counted from the actual retrace, steps of real
// time - with the same figures in the log, to compare
bool oldPacing() {
    static const bool on = envFlag("R2_PACE_OLD");
    return on;
}

}  // namespace

u64 nextRetrace(u64 now, double hz) {
    if (const double ms = jitterTest(); ms > 0.0 && rand() % 3 == 0) {
        const u64 until = now + u64(double(kTbClock) * ms / 1000.0 * double(rand()) / double(RAND_MAX));
        while (tbNow() < until) {
        }
        now = tbNow();
    }
    static u64 checked = 0;
    if (!checked || now - checked > kTbClock || now < checked) {
        checked = now;
        watchDisplay(settings::get().vsync);
    }
    double period = double(kTbClock) / hz, shift = 0.0;
    {
        std::lock_guard lk(s_mu);
        note('r');
        s_locked = false;
        if (s_blankPeriod > 0.0 && settings::get().vsync)
            for (int k = 1; k <= 4 && !s_locked; k++)
                if (std::abs(s_blankPeriod * k - period) < 0.004 * period) {  // (retraceHz picked such a rate)
                    s_locked = true;
                    s_every = k;
                    period = s_blankPeriod * k;
                    if (s_phaseCount > 20) {
                        double off = std::atan2(s_phaseY, s_phaseX) / 6.283185307179586 - kTarget;
                        off -= std::round(off);
                        shift = std::clamp(-off * 0.02, -0.005, 0.005) * s_blankPeriod;
                    }
                }
        if (!s_locked) s_every = 0, s_phaseCount = 0, s_lastRefresh = 0;
    }
    s_stepPeriod = period / double(kTbClock);
    const double t = double(now);
    // the first retrace, a stall (the guest busy, a load), another rate, a state loaded: from here on
    if (s_grid <= 0.0 || std::abs(t - s_grid) > 1.5 * period) s_grid = t;
    // the timer wakes a little late every time: asked for that much earlier
    static double lateEma = 0.0;
    if (oldPacing()) {
        static double due = 0.0;
        const double p = double(kTbClock) / hz, lateOld = due > 0.0 ? std::max(t - due, 0.0) : 0.0;
        if (lateOld < p / 4) lateEma = lateEma * 0.9 + lateOld * 0.1;
        due = t + p - std::min(lateEma, p / 8);
        return u64(due);
    }
    const double late = std::max(t - s_grid, 0.0);
    if (late < period / 4) lateEma = lateEma * 0.9 + late * 0.1;
    s_grid += period + shift;
    return u64(std::max(s_grid - std::min(lateEma, period / 8), t + period * 7.0 / 8.0));
}

double frameStep(double real, double hz) {
    static double owed = 0.0;  // real time not yet given to the game
    static double mean = 0.0;  // how long frames take, over the last ~32
    const double p = s_stepPeriod > 0.0 && std::abs(s_stepPeriod * hz - 1.0) < 0.01 ? s_stepPeriod : 1.0 / hz;
    {
        std::lock_guard lk(s_mu);
        note('f');
    }
    if (real > 0.25) {  // a load, a pause: nothing carried over it
        owed = 0.0, mean = p;
        return real;
    }
    if (oldPacing()) {
        s_rawSq += (real - p) * (real - p);
        s_stepSq += (real - p) * (real - p);
        s_steps++;
        return real;
    }
    mean = mean > 0.0 ? mean + (real - mean) / 32.0 : real;
    owed += real;
    double step = owed;
    if (std::abs(mean - p) < 0.05 * p) {  // the rate is held: whole periods
        const double whole = std::max(std::round(owed / p), 1.0) * p;
        step = whole + (owed - whole) * 0.1;
        s_even++;
    }
    step = std::max(step, 0.0);
    owed -= step;
    s_rawSq += (real - p) * (real - p);
    s_stepSq += (step - p) * (step - p);
    s_steps++;
    return step;
}

std::string perfText() {
    if (!s_steps) return {};
    u32 repeated, doubled;
    {
        std::lock_guard lk(s_mu);
        repeated = s_repeated, doubled = s_doubled;
        s_repeated = s_doubled = 0;
    }
    char b[200];
    int n = snprintf(b, sizeof b, ", frame times +-%.2f ms, steps +-%.2f ms (%u%% even)", std::sqrt(s_rawSq / s_steps) * 1000.0,
                     std::sqrt(s_stepSq / s_steps) * 1000.0, s_even * 100 / s_steps);
    if (s_locked) snprintf(b + n, sizeof b - size_t(n), ", in step with the display: %u refreshes without a new frame, %u with two", repeated, doubled);
    s_rawSq = s_stepSq = 0.0;
    s_steps = s_even = 0;
    return b;
}

}  // namespace rt::pacing
