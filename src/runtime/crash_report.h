// Crash reports (crash_report.cpp): every way the game can crash (main.cpp's fatal, the host
// exception / signal handlers, abort) ends here, so a crash never just closes the window.
//
// What a crash does:
//   1. the session log gets the crash's context under its FATAL lines: the Lua mod (and the
//      script line) running at the time, the level, and the guest call chain with names
//      (config symbols.txt, then debug\functionNames.txt, whose guesses keep their '?');
//   2. debug\crashes\crash_<date>_<time>.txt (the user folder's debug\ when the program runs
//      outside the source tree) holds that, the enabled mods, the build and the last 150 log lines;
//   3. a box (the game window is minimised first) says what broke and offers to open the report.
//      R2_NO_CRASH_BOX=1 and the test runs (R2_HEADLESS, R2_BACKGROUND, R2_INPUT, R2_LOG_STDERR) skip it.
//
// Crashes Windows ends before any handler runs (__fastfail, heap corruption) cannot be reported
// in the process: logs\running.txt names the session's log while the game runs and quit()
// removes it, so a start that still finds it says the last session ended without a report.
#pragma once
#include <string>

namespace rt::crash {

// main.cpp, once the session log is set up (sessionLog: its path, "" none): the running marker,
// and the box about a last session that ended without a report.
void init(const std::string& sessionLog);
// This session's log file ("" none), for tools that point at it.
const std::string& logFile();
// main.cpp's quit(): a normal end (or a reported crash), so the running marker goes.
void sessionEnded();
// The crash's context, report file and box, then quit(code). summary: one line ("guest write of
// unmapped address ..."), already in the log. hostStack: the host call stack goes in the
// report (false when the stack is not usable, e.g. a stack overflow). Never returns; a second
// crash while a report is being made ends the process at once.
[[noreturn]] void report(int code, const char* summary, bool hostStack = true);

}  // namespace rt::crash
