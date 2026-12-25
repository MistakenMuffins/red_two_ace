# Porting notes: Windows-only code in the mod layer

Checked 2026-12-11 against every file in `src\runtime` (our files and the ones we changed from red_two v1.5.2).

## How the code is split

- Platform checks use the same macros as upstream red_two: `_WIN32`, `__APPLE__`, `__ANDROID__`
  (no extra platform header).
- Every Windows-only block in our code sits inside `#ifdef _WIN32` and has an `#else` side,
  so the game already compiles for Mac, Linux and Android.
- Where the `#else` side does nothing yet, it has a `// PORT:` comment that says what a port
  should put there. To find them all: `grep -rn "PORT:" src`.

## Blocks with a real non-Windows side already

| File | What it does |
|---|---|
| crash_report.cpp | UTF-8 file open, folder creation, crash box (SDL message box off Windows) |
| lang.cpp, lua_core.cpp, terrain.cpp | `_wfopen` on Windows, `fopen` elsewhere |
| mod_package.cpp | localtime_s / localtime_r |
| memory.cpp | null page: VirtualAlloc/VirtualFree on Windows, mprotect/madvise elsewhere |

## `PORT:` hooks (empty on other platforms)

All in `crash_report.cpp`:

| Hook | What a port adds |
|---|---|
| askBox | Nothing on Mac/Linux (SDL box). Android shows it only while the activity is alive. |
| openInEditor | Open the report (Mac `open`, Linux `xdg-open`, Android a view intent) |
| findCrashEvent | Read the system's record of the last crash (Mac DiagnosticReports `.ips`, Android exit reasons / tombstones) |
| symbolOf | Function name for a crash offset (`dladdr` or the platform's symbol tools) |
| init (stack guarantee) | `sigaltstack` + `SA_ONSTACK` so a stack overflow still reaches the SIGSEGV handler |

## Windows only, no port needed

- `exit_probe.cpp` (TEMP, Windows x64 only, empty functions elsewhere; it will be removed).
- The Windows Error Reporting setting in main.cpp (`SetErrorMode`) and `tools\TEMP-exit-probe-dumps-*.reg`.
- Build and helper scripts: `tools\build.ps1`, `tools\*.bat`, `.reg` files. Other platforms build with CMake directly.

## Things to know when porting

- Paths: the C++ code joins paths with `/` or `std::filesystem` (fixed 2026-12-11: the crash folder
  fallback used `\`). Backslashes left in the code are only in messages shown to the user, like
  `effects\name.json`. A port may want to show `/` there.
- Paths that mods and level files give (`game_paths.cpp`, `mod_package.cpp`) already turn `\` into `/`.
- Lua, the Lua console, logs and `lua.log` don't depend on the platform.
