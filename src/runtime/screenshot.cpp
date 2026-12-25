// Screenshots (screenshot.h).
#include "screenshot.h"

#include "lang.h"
#include "level_thumb.h"
#include "mods.h"
#include "nav.h"
#include "runtime.h"
#include "savestate.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace rt::screenshot {
namespace {
namespace fs = std::filesystem;

constexpr const char* kOwner = "screenshot";
constexpr unsigned kWidth = 1280, kHeight = 960;  // (the game's 4:3 picture)

bool s_waiting = false;   // asked; the file comes in a later frame
bool s_quiet = false;     // a timed one: logged, no toast
std::vector<double> s_times;  // R2_SCREENSHOT: seconds after the start, soonest first
std::vector<std::string> s_screens;  // R2_SCREENSHOT names: one picture each once that screen is up, in order
constexpr double kSettle = 1.5;      // (seconds on the screen first: its fade-in and slide are over)

fs::path pathOf(const std::string& u) { return fs::path(std::u8string(u.begin(), u.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

std::string newPath() {
    const fs::path dir = pathOf(mods::userDir()) / "screenshots";
    std::error_code ec;
    fs::create_directories(dir, ec);
    const std::time_t now = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &now);
#else
    localtime_r(&now, &tm);
#endif
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", &tm);
    for (int n = 0;; n++) {  // (two in one second: _2, _3, ...)
        const fs::path p = dir / (std::string("red_two_") + stamp + (n ? "_" + std::to_string(n + 1) : std::string()) + ".png");
        if (!fs::exists(p, ec)) return utf8Of(p.lexically_normal());
    }
}

void ask(bool quiet) {
    if (s_waiting) return;
    const std::string why = thumb::request(newPath(), kOwner, kWidth, kHeight);
    if (!why.empty()) {
        logf("shot", "no screenshot: %s", why.c_str());
        if (!quiet) gfx::toast(lang::text("SHOT_FAILED", {why}));
        return;
    }
    s_waiting = true;
    s_quiet = quiet;
}

double secondsSinceStart() {
    static const auto start = std::chrono::steady_clock::now();
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
}  // namespace

void take() { ask(false); }

void tick() {
    static bool parsed = false;
    const double now = secondsSinceStart();
    if (!parsed) {
        parsed = true;
        if (const char* e = std::getenv("R2_SCREENSHOT")) {
            for (const char* p = e; *p;) {
                const char* comma = std::strchr(p, ',');
                const std::string item(p, comma ? comma : p + std::strlen(p));
                char* end = nullptr;
                const double t = std::strtod(item.c_str(), &end);
                if (end != item.c_str() && *end == '\0') {
                    if (t >= 0) s_times.push_back(t);
                } else if (!item.empty()) {
                    s_screens.push_back(item);  // a screen name (nav.h currentScreen)
                }
                p = comma ? comma + 1 : p + item.size();
            }
            std::sort(s_times.begin(), s_times.end());
            logf("shot", "R2_SCREENSHOT: %zu timed, %zu by screen", s_times.size(), s_screens.size());
        }
    }
    if (!s_waiting && !s_times.empty() && now >= s_times.front()) {
        s_times.erase(s_times.begin());
        ask(true);
    }
    if (!s_waiting && !s_screens.empty()) {
        static double since = -1;  // when the screen asked for came up
        if (nav::currentScreen() != s_screens.front()) {
            since = -1;
        } else if (since < 0) {
            since = now;
        } else if (now - since >= kSettle) {
            logf("shot", "R2_SCREENSHOT: on %s", s_screens.front().c_str());
            s_screens.erase(s_screens.begin());
            since = -1;
            ask(true);
        }
    }
    if (!s_waiting) return;
    thumb::Result r;
    if (!thumb::poll(r, kOwner)) return;
    s_waiting = false;
    if (!s_quiet) gfx::toast(r.ok ? lang::text("SHOT_SAVED") : lang::text("SHOT_FAILED", {r.why}));
}

}  // namespace rt::screenshot
