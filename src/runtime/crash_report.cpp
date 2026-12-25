// Crash reports: the context, the report file and the box (crash_report.h).
#include "crash_report.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <dbghelp.h>
#include <shellapi.h>
#include <winevt.h>
#pragma comment(lib, "wevtapi.lib")
#else
#include <SDL3/SDL_messagebox.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <string>
#include <vector>

#include "mods.h"
#include "discord.h"
#include "lang.h"
#include "lua_core.h"
#include "runtime.h"
#include "table.h"

namespace rt::crash {
namespace {

std::string s_sessionLog;  // this session's log ("" none)
std::string s_marker;      // logs\running.txt ("" none)
std::atomic<bool> s_reporting{false};

// ---- files (UTF-8 paths on Windows too) ----------------------------------------------------
FILE* openFile(const std::string& utf8, const char* mode) {
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), -1, w.data(), n);
    wchar_t wm[8] = {};
    for (int i = 0; mode[i] && i < 7; i++) wm[i] = wchar_t(mode[i]);
    return _wfopen(w.c_str(), wm);
#else
    return fopen(utf8.c_str(), mode);
#endif
}

std::string readFirstLine(const std::string& path) {
    std::string out;
    if (FILE* f = openFile(path, "rb")) {
        char buf[1024];
        if (fgets(buf, sizeof buf, f)) out = buf;
        fclose(f);
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

void makeDirs(const std::string& dir) {
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, dir.c_str(), -1, w.data(), n);
    w.resize(wcslen(w.c_str()));
    for (size_t i = 1; i <= w.size(); i++)
        if (i == w.size() || w[i] == L'\\' || w[i] == L'/') CreateDirectoryW(w.substr(0, i).c_str(), nullptr);
#else
    for (size_t i = 1; i <= dir.size(); i++)
        if (i == dir.size() || dir[i] == '/') mkdir(dir.substr(0, i).c_str(), 0755);
#endif
}

std::string parentDir(const std::string& path) {
    const size_t s = path.find_last_of("\\/");
    return s == std::string::npos ? std::string() : path.substr(0, s);
}

bool quietRun() {
    return envFlag("R2_NO_CRASH_BOX") || envFlag("R2_HEADLESS") || envFlag("R2_BACKGROUND") || getenv("R2_INPUT") ||
           envFlag("R2_LOG_STDERR");
}

// ---- the box ---------------------------------------------------------------------------------
// true: the user asked to open the file (question: "Open ... now?", asked under text where a file can be opened)
bool askBox(const std::string& title, const std::string& text, const std::string& question, bool hideGame) {
    if (quietRun()) return false;
#ifdef _WIN32
    if (hideGame) {  // (the window would cover a box shown over a fullscreen game)
        EnumWindows([](HWND h, LPARAM) -> BOOL {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == GetCurrentProcessId() && IsWindowVisible(h)) ShowWindowAsync(h, SW_MINIMIZE);
            return TRUE;
        }, 0);
    }
    auto wide = [](const std::string& s) {
        const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
        std::wstring w(size_t(n > 0 ? n : 1), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
        return w;
    };
    return MessageBoxW(nullptr, wide(text + "\n\n" + question).c_str(), wide(title).c_str(),
                       MB_YESNO | MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND | MB_TASKMODAL) == IDYES;
#else
    // PORT: other platforms use SDL's box (Mac, Linux; Android only while the activity is still alive)
    (void)hideGame;
    (void)question;  // (no reliable way to open a file from here everywhere: the box only says where it is)
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, title.c_str(), text.c_str(), nullptr);
    return false;
#endif
}

void openInEditor(const std::string& path) {
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
    std::wstring w(size_t(n > 0 ? n : 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, w.data(), n);
    ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
    // PORT: open the report in a text viewer (Mac: "open", Linux: "xdg-open", Android: a view intent)
    (void)path;
#endif
}

// ---- names for guest addresses -----------------------------------------------------------------
// Function starts (the recompiler's table) and names: config symbols.txt (built in), then
// debug\functionNames.txt ("fn 7FC11450 = Name?   # ..."), read at the crash (no rebuild for new names).
struct Names {
    std::vector<u32> starts;
    std::vector<std::pair<u32, std::string>> names;  // sorted by address, symbols.txt's first
    void load() {
        if (!g_region) return;  // (a crash before the release is known: no names)
        for (u32 i = 0; i < g_region->funcCount; i++) starts.push_back(g_region->funcs[i].addr);
        std::sort(starts.begin(), starts.end());
        for (const SymName* s = g_region->names; s->name; s++) names.push_back({s->addr, s->name});
        const std::string dbgDir = mods::debugDir();
        const char* dbg = dbgDir.c_str();
        if (dbg && *dbg) {
            if (FILE* f = openFile(std::string(dbg) + "functionNames.txt", "rb")) {
                char line[1024];
                while (fgets(line, sizeof line, f)) {
                    unsigned a = 0;
                    char name[256] = "";
                    if (sscanf(line, "fn %x = %255s", &a, name) == 2) names.push_back({u32(a), name});
                }
                fclose(f);
            }
        }
        std::stable_sort(names.begin(), names.end(), [](const auto& x, const auto& y) { return x.first < y.first; });
    }
    const char* exact(u32 a) const {
        auto it = std::lower_bound(names.begin(), names.end(), a, [](const auto& p, u32 v) { return p.first < v; });
        return it != names.end() && it->first == a ? it->second.c_str() : nullptr;
    }
    // "7FC114B0 in ModelAnimSetTime? (7FC11450+0x60)"
    std::string describe(u32 a) const {
        char buf[320];
        auto it = std::upper_bound(starts.begin(), starts.end(), a);
        if (it == starts.begin()) {
            snprintf(buf, sizeof buf, "%08X", a);
            return buf;
        }
        const u32 fn = *(it - 1);
        const char* n = exact(fn);
        snprintf(buf, sizeof buf, "%08X in %s (%08X+0x%X)", a, n ? n : "unnamed", fn, a - fn);
        return buf;
    }
};

// The 8-digit addresses of guestBacktrace()'s line, named
std::string namedChain(const Names& names) {
    const std::string bt = guestBacktrace();
    const size_t colon = bt.find("): ");
    if (colon == std::string::npos) return {};
    std::string out;
    for (size_t i = colon + 3; i + 8 <= bt.size(); i++) {
        if (i > 0 && isxdigit((unsigned char)(bt[i - 1]))) continue;
        size_t k = 0;
        while (k < 8 && isxdigit((unsigned char)(bt[i + k]))) k++;
        if (k != 8 || (i + 8 < bt.size() && isxdigit((unsigned char)(bt[i + 8])))) continue;
        const u32 a = u32(strtoul(bt.substr(i, 8).c_str(), nullptr, 16));
        if (a) out += (out.empty() ? "" : "\n    < ") + names.describe(a);
        i += 7;
    }
    return out;
}

std::string levelText() {
    const int l = discLevel();
    if (l < 0) return "none yet";
    char buf[160];
    const char* what = discord::missionName(l);
    snprintf(buf, sizeof buf, "l%02d%s%s%s", l, *what ? " (" : "", what, *what ? ")" : "");
    return buf;
}

// the session log's first n lines (the build) and last n lines
void copyLog(FILE* out, int head, int tail) {
    if (s_sessionLog.empty()) return;
    FILE* f = fopen(s_sessionLog.c_str(), "rb");  // (the narrow path main.cpp opened it with)
    if (!f) return;
    std::deque<std::string> last;
    char line[4096];
    int n = 0;
    fprintf(out, "\n---- session log %s: first lines ----\n", s_sessionLog.c_str());
    while (fgets(line, sizeof line, f)) {
        if (n++ < head) fputs(line, out);
        last.emplace_back(line);
        if (int(last.size()) > tail) last.pop_front();
    }
    fclose(f);
    fprintf(out, "\n---- session log: last %d lines ----\n", int(last.size()));
    for (const std::string& l : last) fputs(l.c_str(), out);
}

std::string stamp() {
    const time_t now = time(nullptr);
    char b[32];
    strftime(b, sizeof b, "%Y-%m-%d_%H-%M-%S", localtime(&now));
    return b;
}


// ---- a session that ended unreported: what Windows says about it -------------------------------
// A fail-fast (__fastfail, a failed CRT/STL check, host heap corruption) ends the process inside the kernel: no
// handler of ours runs. Windows still writes an "Application Error" event (1000) with the exception code and the
// faulting module + offset. Next start reads it from the Application log and writes it as a crash report.
struct WinCrashEvent {
    bool found = false;
    std::string when, module, code, offset, appStamp, raw;
};

#ifdef _WIN32
std::string narrow(const wchar_t* w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n > 0 ? n : 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    s.resize(strlen(s.c_str()));
    return s;
}
// the texts of every <Data> element, in order (event 1000: AppName, AppVersion, AppTimeStamp, ModuleName,
// ModuleVersion, ModuleTimeStamp, ExceptionCode, FaultingOffset, ...)
std::vector<std::string> eventData(const std::string& xml) {
    std::vector<std::string> out;
    for (size_t p = 0; (p = xml.find("<Data", p)) != std::string::npos;) {
        const size_t gt = xml.find('>', p);
        if (gt == std::string::npos) break;
        if (xml[gt - 1] == '/') { out.emplace_back(); p = gt; continue; }
        const size_t end = xml.find("</Data>", gt);
        if (end == std::string::npos) break;
        out.push_back(xml.substr(gt + 1, end - gt - 1));
        p = end;
    }
    return out;
}
// UTC seconds of the event's <TimeCreated SystemTime='2026-12-11T18:51:58.12Z'/>, 0 unknown
time_t eventTime(const std::string& xml, std::string* text) {
    const size_t p = xml.find("SystemTime=");
    int Y, M, D, h, m, sec;
    if (p == std::string::npos || sscanf(xml.c_str() + p + 12, "%d-%d-%dT%d:%d:%d", &Y, &M, &D, &h, &m, &sec) != 6) return 0;
    tm t{};
    t.tm_year = Y - 1900, t.tm_mon = M - 1, t.tm_mday = D, t.tm_hour = h, t.tm_min = m, t.tm_sec = sec;
    const time_t utc = _mkgmtime(&t);
    if (text) {
        char b[64];
        strftime(b, sizeof b, "%Y-%m-%d %H:%M:%S (local)", localtime(&utc));
        *text = b;
    }
    return utc;
}
#endif

// the newest Application Error event of red_two.exe at or after `since` (UTC seconds; the last session's start)
WinCrashEvent findCrashEvent(time_t since) {
    WinCrashEvent ev;
#ifdef _WIN32
    const wchar_t* query = L"*[System[Provider[@Name='Application Error'] and EventID=1000 and "
                           L"TimeCreated[timediff(@SystemTime) <= 604800000]]]";
    EVT_HANDLE q = EvtQuery(nullptr, L"Application", query, EvtQueryChannelPath | EvtQueryReverseDirection);
    if (!q) return ev;
    EVT_HANDLE hs[16];
    DWORD got = 0;
    while (!ev.found && EvtNext(q, 16, hs, 0, 0, &got)) {
        for (DWORD i = 0; i < got; i++) {
            if (!ev.found) {
                DWORD used = 0, props = 0;
                EvtRender(nullptr, hs[i], EvtRenderEventXml, 0, nullptr, &used, &props);
                std::wstring w(used / sizeof(wchar_t) + 1, L'\0');
                if (EvtRender(nullptr, hs[i], EvtRenderEventXml, DWORD(w.size() * sizeof(wchar_t)), w.data(), &used, &props)) {
                    const std::string xml = narrow(w.c_str());
                    const std::vector<std::string> d = eventData(xml);
                    std::string when;
                    const time_t t = eventTime(xml, &when);
                    if (d.size() >= 8 && _stricmp(d[0].c_str(), "red_two.exe") == 0) {
                        if (t && since && t + 5 < since) {  // (older than the last session: nothing about it)
                            for (DWORD k = i; k < got; k++) EvtClose(hs[k]);
                            got = 0;
                            break;
                        }
                        ev.found = true;
                        ev.when = when, ev.appStamp = d[2], ev.module = d[3], ev.code = d[6], ev.offset = d[7];
                        for (size_t k = 0; k < d.size(); k++) ev.raw += (k ? " | " : "") + d[k];
                    }
                }
            }
            if (hs[i]) EvtClose(hs[i]);
        }
    }
    EvtClose(q);
#else
    // PORT: the system's own record of the last session's crash (Mac: ~/Library/Logs/DiagnosticReports/red_two*.ips,
    // Android: ActivityManager.getHistoricalProcessExitReasons / tombstones); fill ev the same way
    (void)since;
#endif
    return ev;
}

std::string codeMeaning(const std::string& code) {
    const unsigned long c = strtoul(code.c_str(), nullptr, 16);
    switch (c) {
    case 0xC0000409: return "a fail-fast (__fastfail: a failed safety check, e.g. a bad STL index or iterator, "
                            "an invalid CRT argument, a stack buffer overrun)";
    case 0xC0000374: return "host heap corruption (a write past a C++ allocation or a double free)";
    case 0xC00000FD: return "a stack overflow (endless recursion)";
    case 0xC0000005: return "an access violation (a bad pointer) that no handler caught";
    case 0x80000003: return "a breakpoint / assert";
    case 0xC0000602: return "a fail-fast exception";
    default: return "see the code";
    }
}

// "red_two.exe+0x1234" -> the function name, when this exe is the one that crashed (same PE time stamp)
std::string symbolOf(const WinCrashEvent& ev) {
#ifdef _WIN32
    if (_stricmp(ev.module.c_str(), "red_two.exe") != 0) return {};
    const auto base = reinterpret_cast<const unsigned char*>(GetModuleHandleW(nullptr));
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (strtoul(ev.appStamp.c_str(), nullptr, 16) != nt->FileHeader.TimeDateStamp)
        return "(red_two.exe was rebuilt since: no name for the offset)";
    const unsigned long long off = strtoull(ev.offset.c_str(), nullptr, 16);
    const HANDLE proc = GetCurrentProcess();
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
    SymInitialize(proc, nullptr, TRUE);
    alignas(SYMBOL_INFO) char buf[sizeof(SYMBOL_INFO) + 256];
    auto* si = reinterpret_cast<SYMBOL_INFO*>(buf);
    si->SizeOfStruct = sizeof(SYMBOL_INFO);
    si->MaxNameLen = 255;
    DWORD64 disp = 0;
    const DWORD64 addr = DWORD64(base) + off;
    if (!SymFromAddr(proc, addr, &disp, si)) return {};
    char out[640];
    IMAGEHLP_LINE64 line{};
    line.SizeOfStruct = sizeof line;
    DWORD ldisp = 0;
    if (SymGetLineFromAddr64(proc, addr, &ldisp, &line))
        snprintf(out, sizeof out, "%s+0x%llx (%s:%lu)", si->Name, (unsigned long long)disp, line.FileName, line.LineNumber);
    else
        snprintf(out, sizeof out, "%s+0x%llx", si->Name, (unsigned long long)disp);
    return out;
#else
    // PORT: a function name for a crash offset in our own binary (dladdr, or the platform's symbol tools)
    (void)ev;
    return {};
#endif
}

// the last session's start from its log name (red_two_2026-12-11_12-40-27.log, local time), 0 unknown
time_t logStart(const std::string& log) {
    const size_t p = log.find("red_two_");
    int Y, M, D, h, m, s;
    if (p == std::string::npos || sscanf(log.c_str() + p + 8, "%d-%d-%d_%d-%d-%d", &Y, &M, &D, &h, &m, &s) != 6) return 0;
    tm t{};
    t.tm_year = Y - 1900, t.tm_mon = M - 1, t.tm_mday = D, t.tm_hour = h, t.tm_min = m, t.tm_sec = s, t.tm_isdst = -1;
    return mktime(&t);
}

// the report for a session that ended unreported; its path, "" none written
std::string reportUnreported(const std::string& lastLog, const WinCrashEvent& ev) {
    const std::string dbgDir = mods::debugDir();
    const char* dbg = dbgDir.c_str();
    const std::string dir = (dbg && *dbg ? std::string(dbg) : parentDir(lastLog) + "/") + "crashes";
    const std::string file = dir + "/crash_" + stamp() + "_last_session.txt";
    makeDirs(dir);
    FILE* f = openFile(file, "wb");
    if (!f) return {};
    fprintf(f, "Red Two crash report (written at the next start, %s)\n\n", stamp().c_str());
    fprintf(f, "The session of %s ended without closing normally and without a crash report of its own.\n\n", lastLog.c_str());
    if (ev.found) {
        const std::string sym = symbolOf(ev);
        fprintf(f, "Windows' Application Error event: %s\n  exception %s: %s\n  in %s at offset %s%s%s\n  event data: %s\n",
                ev.when.c_str(), ev.code.c_str(), codeMeaning(ev.code).c_str(), ev.module.c_str(), ev.offset.c_str(),
                sym.empty() ? "" : "\n  = ", sym.c_str(), ev.raw.c_str());
    } else {
        fprintf(f, "Windows logged no Application Error for it: it was most likely ended from outside (Task Manager, "
                   "the build script, a shutdown) or Windows' event log is off.\n");
    }
    FILE* in = openFile(lastLog, "rb");
    if (in) {
        std::deque<std::string> last;
        char line[4096];
        while (fgets(line, sizeof line, in)) {
            last.emplace_back(line);
            if (last.size() > 200) last.pop_front();
        }
        fclose(in);
        fprintf(f, "\n---- its log: last %d lines ----\n", int(last.size()));
        for (const std::string& l : last) fputs(l.c_str(), f);
    }
    fclose(f);
    return file;
}
}  // namespace

const std::string& logFile() { return s_sessionLog; }

void init(const std::string& sessionLog) {
    s_sessionLog = sessionLog;
    if (sessionLog.empty()) return;
    const std::string dir = parentDir(sessionLog);
    s_marker = (dir.empty() ? std::string() : dir + (dir.find('\\') != std::string::npos ? "\\" : "/")) + "running.txt";
    const std::string last = readFirstLine(s_marker);
    if (!last.empty() && last != sessionLog) {
        logf("crash", "the last session (log %s) ended without closing normally and without a crash report", last.c_str());
        const WinCrashEvent ev = findCrashEvent(logStart(last));
        if (ev.found)
            logf("crash", "Windows' event for it: exception %s (%s) in %s at offset %s; %s", ev.code.c_str(),
                 codeMeaning(ev.code).c_str(), ev.module.c_str(), ev.offset.c_str(), symbolOf(ev).c_str());
        const std::string file = reportUnreported(last, ev);
        if (!file.empty()) logf("crash", "report for it: %s", file.c_str());
        // Asked only for a real crash (Windows logged an exception for it). A session ended from outside (Task Manager,
        // the build script, a test run stopped) gets the log line and the report file above, no box.
        if (ev.found) {
            // (a box at the start, not from a crash handler: its texts come from menus\text)
            const std::string text =
                lang::text("CRASH_LAST_TEXT", {ev.code, codeMeaning(ev.code), ev.module, ev.offset}) + "\n\n" +
                (file.empty() ? lang::text("CRASH_LAST_LOG", {last}) : lang::text("CRASH_LAST_REPORT", {file}));
            if (askBox(lang::text("CRASH_LAST_TITLE"), text,
                       lang::text(file.empty() ? "CRASH_OPEN_LOG" : "CRASH_OPEN_REPORT"), false))
                openInEditor(file.empty() ? last : file);
        }
    }
    if (FILE* f = fopen(s_marker.c_str(), "wb")) {
        fprintf(f, "%s\n", sessionLog.c_str());
        fclose(f);
    }
    // Exits no handler saw (2026-12-11: the game closed with no report and no Windows error event):
    // - exit() from anywhere (a library, a thread, main returning): quit() never runs atexit handlers (TerminateProcess
    //   / _exit), so any atexit call here is an unexpected end; its report has the calling thread's stack. (A bare
    //   ExitProcess skips these too: not caught.)
    // - a stack overflow: the handler needs stack of its own, else Windows ends the process silently.
    std::atexit([] { report(5, "the game was ended through exit(), not by closing it (a library or a thread asked "
                               "the process to end)", true); });
#ifdef _WIN32
    ULONG guarantee = 256 * 1024;  // (this thread; a fiber's stack may need its own)
    SetThreadStackGuarantee(&guarantee);
#else
    // PORT: on POSIX a stack overflow only reaches main.cpp's SIGSEGV handler if it runs on its own stack
    // (sigaltstack + SA_ONSTACK); without that the process ends with no report
#endif
}

void sessionEnded() {
    if (s_marker.empty()) return;
    if (readFirstLine(s_marker) == s_sessionLog) remove(s_marker.c_str());  // (a restarted game may own it already)
}

void report(int code, const char* summary, bool hostStack) {
    if (s_reporting.exchange(true)) {  // a crash inside the report
        fprintf(stderr, "FATAL: another crash while the crash report was being made\n");
        quit(code);
    }
    Names names;
    names.load();
    const std::string chain = namedChain(names);
    const std::string luaCtx = lua::crashContext();
    const std::string level = levelText();
    const std::string dir = lua::debugDir() + "/crashes";
    const std::string file = dir + "/crash_" + stamp() + ".txt";

    // the log: under the FATAL lines
    fprintf(stderr, "  Lua: %s\n  level: %s\n", luaCtx.empty() ? "no mod running" : luaCtx.c_str(), level.c_str());
    if (!chain.empty()) fprintf(stderr, "  named calls (newest first): %s\n", chain.c_str());
    fprintf(stderr, "  crash report: %s\n", file.c_str());
    fflush(stderr);

    makeDirs(dir);
    bool written = false;
    if (FILE* f = openFile(file, "wb")) {
        fprintf(f, "Red Two crash report %s\n\n%s\n\n", stamp().c_str(), summary);
        fprintf(f, "Lua:   %s\nlevel: %s\n", luaCtx.empty() ? "no mod running" : luaCtx.c_str(), level.c_str());
        if (!chain.empty()) fprintf(f, "\nguest calls (newest first):\n    %s\n", chain.c_str());
        if (lua::started()) {
            fprintf(f, "\nLua mods loaded:");
            for (int i = 0; i < lua::modCount(); i++) fprintf(f, " %s%s", lua::modName(i), lua::modFailed(i) ? " (off: failed)" : "");
            fprintf(f, "\n");
        }
        if (hostStack) {
            fprintf(f, "\n");
            printHostStack(f, 1);
        }
        copyLog(f, 4, 150);
        fclose(f);
        written = true;
    }
    sessionEnded();

    std::string text = "Red Two crashed.\n\n" + std::string(summary) + "\n";
    if (!chain.empty()) text += "\nIn: " + chain.substr(0, chain.find('\n')) + "\n";
    text += "Lua: " + (luaCtx.empty() ? std::string("no mod running") : luaCtx) + "\nLevel: " + level + "\n";
    // (English: a crash handler does not read the language's text files)
    text += written ? "\nThe crash report is saved as\n" + file
                    : "\nThe crash report could not be written. The session log has the details:\n" + s_sessionLog;
    if (askBox("Red Two crashed", text, written ? "Open the report now?" : "Open the log now?", true))
        openInEditor(written ? file : s_sessionLog);
    quit(code);
}

}  // namespace rt::crash
