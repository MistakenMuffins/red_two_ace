// Runtime internals shared by the host side (not used by generated code).
#pragma once
#include <cstdarg>
#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "ctx.h"

namespace rt {

// --- logging --------------------------------------------------------------------------
void logf(const char* tag, const char* fmt, ...);
[[noreturn]] void fatal(const char* fmt, ...);
[[noreturn]] void quit(int code);  // terminate now (no DLL teardown)
const char* symName(u32 addr);  // nearest known name or nullptr
std::string describeAddr(u32 addr);
bool envFlag(const char* name);
std::string traceRing(int n);  // recent guest function entries (R2_TRACE)
void printTraceRing(FILE* f, int n);
void debugInit();  // R2_LOGFN, R2_WATCH
void dumpThreads();  // guest OSThread list (debugging)
u32 peekGuest32(u32 a);  // a guest word without faulting (VM pages not mapped read as 0)
std::string gpuStateText();  // hw.cpp: the GP's FIFO, breakpoint, PE and PI state (stall reports)
std::string guestBacktrace();  // threads.cpp: the running guest thread's call chain (fatal errors)
void printHostStack(FILE* f, int skip);  // main.cpp: the host call stack, symbolized (fatal errors)
#ifndef _WIN32
[[noreturn]] void hostCrash(int sig, void* siginfo, void* ucontext);  // main.cpp: a host crash (signal handlers)
#endif

// --- memory ---------------------------------------------------------------------------
constexpr u32 kMem1Size = 0x01800000;
constexpr u32 kVmBase = 0x7E000000, kVmSize = 0x02000000;
constexpr u32 kLockedCache = 0xE0000000, kLockedCacheSize = 0x4000;
// The port's own guest memory, past the end of MEM1 in the BAT window (no game code addresses
// it): enlarged copies of tables the game sizes for its 4:3 view (hle_game.cpp, port tables).
// Committed at start and saved in states.
constexpr u32 kPortArena = 0x8F000000, kPortArenaSize = 0x80000;
// its last 4 KiB: strings the game's text code points at for the port's own text in its menus,
// and rectangles its functions fill (hle_game.cpp)
constexpr u32 kPortScratch = kPortArena + kPortArenaSize - 0x1000;
// The game's pager runs on a stack of its own, after the arena (vm.cpp pageFault): a page fault
// comes in the middle of a recompiled function, whose stack pointer may be in a host register only
constexpr u32 kPagerStack = kPortArena + kPortArenaSize, kPagerStackSize = 0x10000;
constexpr u32 kPortMapped = kPortArenaSize + kPagerStackSize;
// The game's heap extension: 232 MiB of RAM right after MEM1 (physical 0x01800000-0x0EFFFFFF,
// cached 0x81800000-0x8EFFFFFF, up to the port arena), which the game is never told about
// (0x80000028 says 24 MiB) and only gets for an allocation its full heap would fail, or that a
// mod asks for (donor packs: hle_game.cpp, heap extension). The game's GX code keeps 24 bits of
// texture address (>> 5) and 30 of vertex array address, so all of it is reachable for drawing.
// The uncached mirror (0xC0000000) maps only the first kMem1Uncached: 0xC8000000 up is the EFB
// and the hardware registers (ctx.h isIo). Was 8 MiB until 2026-12-03 (the Star Destroyer did
// not fit in the Hangar).
constexpr u32 kMem1Ext = 0x0D800000, kMem1Mapped = kMem1Size + kMem1Ext;
constexpr u32 kMem1Uncached = 0x08000000;
static_assert(0x80000000u + kMem1Mapped <= kPortArena, "the heap extension runs into the port arena");
// end of guest RAM at 0x80000000 (MEM1 and the heap extension): for pointer sanity checks
constexpr u32 kGuestRamEnd = 0x80000000u + kMem1Mapped;
// A guest pointer: word aligned, in the game's code (0x7E000000 up) or RAM, the heap extension included. The one copy
// for every file (2026-12-09: 45 files kept their own, and 11 of them stopped at 0x81800000, missing the heap extension)
inline bool guestPtr(u32 p) { return (p & 3) == 0 && p >= 0x7E000000u && p < kGuestRamEnd; }
// Guest reads that never fault (peekGuest32: memory not mapped reads 0), for pointers that may be stale or wrong; a word
// address not word aligned reads 0. The one copy for every file (2026-12-13: 44 files kept their own, in four guards)
inline u32 pk32(u32 a) { return (a & 3) == 0 ? peekGuest32(a) : 0; }
inline u32 pk16(u32 a) { return (pk32(a & ~3u) >> (16 - 8 * (a & 2))) & 0xFFFF; }
inline u32 pk8(u32 a) { return (pk32(a & ~3u) >> (24 - 8 * (a & 3))) & 0xFF; }
inline float pkf(u32 a) { return bflt(pk32(a)); }
// A float read from guest memory (rd32: a bad address faults, as the game's lfs would). The one copy for every file
// (2026-12-15: 6 files kept their own)
inline float rdf(u32 a) { return bflt(rd32(a)); }
// A float into guest memory, rounded to single (what the game's stfs of a single-precision result stores), and a float
// argument into f<i> (its paired single too). The one copy for every file (2026-12-15: 24 files kept their own)
inline void wrf(u32 a, double v) { wr32(a, d2s(rsingle(v))); }
inline void setF(Ctx& c, int i, double v) { c.f[i] = c.ps1[i] = rsingle(v); }
// The heap extension's last 256 KiB are never given out: custom laser bolt colours keep their recoloured textures there
// (bolt_tex.cpp; a GX texture address is 24 bits >> 5, so it is reachable)
constexpr u32 kBoltTexSize = 0x40000, kBoltTex = kGuestRamEnd - kBoltTexSize;
// and the 1 MiB below that: the extra laser bolt banks (bolt_pool.cpp; graphics.json effect_limits above 1x)
constexpr u32 kBoltBanksSize = 0x100000, kBoltBanks = kBoltTex - kBoltBanksSize;
// and the 512 KiB below that: the mission select panels' mosaic of custom mission pictures (mission_previews.cpp)
constexpr u32 kPreviewTexSize = 0x80000, kPreviewTex = kBoltBanks - kPreviewTexSize;
constexpr u32 kExtReservedSize = kBoltTexSize + kBoltBanksSize + kPreviewTexSize;
constexpr u32 kExtReserved = kGuestRamEnd - kExtReservedSize;  // (where the reserved room starts)
// The heap extension's allocator (hle_game.cpp). heapExtFirst(true): the game's HeapAlloc calls
// on this thread take the extension first instead of only when MEM1 is full (donor packs, so
// mod assets leave the level's own heap alone); heapExtCells: the blocks in use (save states).
void heapExtFirst(bool on);
void heapExtCells(std::vector<std::pair<u32, u32>>& out);  // cell address, size (header included)
bool memInit();
// The null page (memory.cpp; play_mode.cpp, a custom level with no player craft): while on, the game's thread reads
// zeros at guest 0x0000-0xFFFF (a null object pointer) instead of faulting, and each function that does is logged
// once. nullPageFrame (the game's thread, once a frame) wipes what was written there.
void nullPageSet(bool on);
void nullPageFrame();
// MEM1 or its extension (guest RAM at g_base + a)
inline bool isMem1(u32 a) { return (a >= 0x80000000u && a < 0x80000000u + kMem1Mapped) || (a >= 0xC0000000u && a < 0xC0000000u + kMem1Uncached); }
// Physical address (as DMA engines see it) -> host pointer into MEM1, or nullptr.
u8* physPtr(u32 phys, u32 len);
#if R2_FASTMEM
int mem1Fd();  // the memfd MEM1 is mapped from (vm.cpp maps its pages into the VM region)
#endif
// Host address space reserved with no memory behind it (nullptr: none), and memory committed in
// it later (zeroed; false: none). For buffers that grow without moving (hw.cpp's ARAM).
u8* hostReserve(u64 len);
bool hostCommit(u8* p, u64 len);

// --- VM region (vm.cpp) ---------------------------------------------------------------
void vmFlushAll();
void vmSetSdr1(u32 v);
void vmAramReport();  // R2_VM_SLOTS: the game's ARAM swap slots

// --- releases of the game (cpu.cpp) -----------------------------------------------------
// One program holds the recompiled code of every release it was built with (kReleases; table.h).
// The disc decides which one runs: selectRegion before the game boots (also sets up the function
// tables). The port's own code names the game's functions and data by their USA addresses; GA()
// gives the same thing's address in the release being run.
struct ReleaseInfo {
    const char* id;       // the disc's game ID
    const char* name;     // where it was sold
    const char* dolphin;  // the folder Dolphin keeps its saves in (GC\USA, GC\EUR, GC\JAP)
    bool pal;             // a PAL disc: asks for 60 Hz at start
    const char* text;     // the language of its text; nullptr: English only (the USA disc)
};
extern const ReleaseInfo kReleases[7];                        // every release of the game (revision 0)
const ReleaseInfo* releaseInfo(const std::string& gameId);  // nullptr: not one of them
struct RegionCode;
const RegionCode* findRegion(const std::string& gameId);  // nullptr: not built into this program
void selectRegion(const RegionCode* r);
const char* regionId();          // "GSWE64" ... ("" before selectRegion)
bool regionUsa();                // the USA release (GSWE64)
bool regionPal();                // a PAL release (ReleaseInfo::pal)
u32 regionGameObject();          // the game object in this release (the USA's 0x7FDE8000; the later build's own)
std::string regionList();        // the releases built in, for messages ("USA (GSWE64), Europe (GSWP64)")
const char* regionName(const std::string& gameId);  // "USA", "Europe", "Japan", or ""
// The game ID of the disc being run, or before it boots of the disc chosen so far (the launcher
// can pick another): "GSWE64" when none is known. For per-release files (the card, Dolphin's saves).
std::string currentGameId();
void setDiscPathForId(const std::string* path);  // main.cpp: the disc path it decides on (and the launcher changes)
u32 regionAddr(u32 usa);         // fatal if the release has no counterpart (tools/region_match.py)
bool regionAddrKnown(u32 usa, u32* here = nullptr);
bool inGameCode(u32 a);          // inside the release's code sections (codes.cpp)
// The address of a USA function / variable / code location in the release being run (once per
// use site: the release never changes while the program runs)
#define GA(usa) ([]() -> ::rt::u32 { static const ::rt::u32 v = ::rt::regionAddr(usa); return v; }())
// An address in the running release's own terms, for something only that release has (not
// translated; tools/region_match.py skips it)
#define NATIVE(addr) (addr)
// A hooked function's own translated body (hooks.txt "hle <name>"), by the hook's name
GuestFn origFn(const char* hleName);
#define ORIG(name) ([]() -> ::rt::GuestFn { static const ::rt::GuestFn f = ::rt::origFn(#name); return f; }())
// Call the game's function at a guest address (e.g. GA(0x7FC14B8C))
void dispatch(Ctx& c, u32 addr);

// --- guest functions ------------------------------------------------------------------
GuestFn lookupFn(u32 addr);
GuestFn lookupOrig(u32 addr);  // translated body of a hooked function
void tableInit();
void interpret(Ctx& c, u32 addr);  // interp.cpp: code with no recompiled function
// profiler.cpp: R2_PROFILE=<seconds> (call on the guest's host thread: that one is sampled, or with R2_PROFILE_THREAD=<name>
// the thread of that name, e.g. "GX worker"; a wrong name logs the names there are)
void profilerStart();
void profilerNameThread(const char* name);  // the calling thread's name in the profiler, the stall reports and a debugger
// profiler.cpp, always on: stall reports (no frame for 250 ms: where the game thread is) and a
// perf line every 30 s. diagStart on the guest's host thread; diagFramePresented per frame.
void diagStart();
void diagFramePresented(u32 draws, u64 presentTb);  // presentTb: time in aurora_end_frame
void diagUiFrame();  // the launcher's / shader preparation's frame loop is alive (stall reports there too)
extern u64 g_idleTb;  // time the guest's host thread waited for the next event (idleWait)

// --- time and events ------------------------------------------------------------------
constexpr u64 kBusClock = 162000000, kCpuClock = 486000000, kTbClock = kBusClock / 4;
u64 tbNow();                       // guest time base (40.5 MHz)
void clockInit();                  // cpu.cpp: the console's clock (time base, RTC) at the PC's local time
u32 rtcSeconds();                  // cpu.cpp: the RTC (local seconds since 2000-01-01)
void schedule(int id, u64 atTb);   // (re)arm event id at time base value
void unschedule(int id);
bool scheduled(int id);
void eventsInit();
void runDueEvents();               // on the guest thread: fire every due event
void wakeGuest();                  // from any host thread: make the guest poll
enum Event : int {
    EV_VI = 0,
    EV_DEC,
    EV_DI,
    EV_AI,
    EV_ARAM,
    EV_DSP,
    EV_SI,
    EV_EXI0,
    EV_EXI1,
    EV_EXI2,
    EV_COUNT
};
void decWrite(u32 v);
u32 decRead();

// --- interrupts -----------------------------------------------------------------------
// PI interrupt sources (INTSR bits)
enum : u32 {
    PI_ERROR = 1 << 0,
    PI_RSW = 1 << 1,
    PI_DI = 1 << 2,
    PI_SI = 1 << 3,
    PI_EXI = 1 << 4,
    PI_AI = 1 << 5,
    PI_DSP = 1 << 6,
    PI_MEM = 1 << 7,
    PI_VI = 1 << 8,
    PI_PE_TOKEN = 1 << 9,
    PI_PE_FINISH = 1 << 10,
    PI_CP = 1 << 11,
    PI_DEBUG = 1 << 12,
    PI_HSP = 1 << 13,
};
void piSetIrq(u32 bits, bool on);
bool piPending();
bool decPending();
void decAck();

// --- threads (threads.cpp) ------------------------------------------------------------
void threadsInit(Ctx*& bootCtx);
Ctx& curCtx();
void deliverException(Ctx& c, u32 exc, u32 pc);

// --- devices --------------------------------------------------------------------------
// disc_reader.cpp: the disc image. discRead reads at once (boot); the DVD drive asks for a read
// with discPrefetch when it starts one (the reader thread brings it in, and what follows it) and
// takes the bytes with discTake when the emulated transfer ends - Pending: not in yet, finish
// later (discLate logs a long wait); Failed: past the disc or unreadable.
bool discOpen(const std::string& path);
bool discRead(u64 off, void* dst, u32 len);
void discPrefetch(u64 off, u32 len);
enum class DiscData { Ready, Pending, Failed };
DiscData discTake(u64 off, void* dst, u32 len);
void discLate(u64 off, u32 len, double ms);
// main.cpp: whether an image is the disc Red Two needs (Rogue Leader, USA, GSWE64 revision 0):
// "" if so, else why not in a sentence; *what: what it is ("Star Wars Rogue Squadron II (GSWE64),
// RVZ image, 1.4 GiB") when it could be read
std::string discProblem(const std::string& path, std::string* what = nullptr);
std::string discFileAt(u64 off);  // "path+0xoffset" of the disc file containing off (debugging)
// main.cpp: a DVD read starting at off (hw.cpp diStart). Inside a level resource of
// Rogue2/lvlPackNN.dat (lNN in its .dir) the level the game loads: logged when it changes, and
// Discord Rich Presence names it.
void discNoteRead(u64 off);
int discLevel();  // the level the game read last (NN of lNN; -1 none yet): log lines
void discSetLevel(int level);  // (a save state's; logged when it changes)
void hwInit();
void viFrameHook();  // called once per guest frame (XFB handoff)
bool viIsFramebuffer(u32 addr);  // hw.cpp: has the VI been told to scan out this XFB?
void viSetRate(int fps);   // hw.cpp: retrace rate (60 = 59.94 Hz NTSC, or 90/120/144)
void viSetRateHz(double hz);  // hw.cpp: any retrace rate
// gx_bridge.cpp: the retrace rate to play at - the frame rate setting, or with V-Sync on the
// display's refresh (or a whole fraction of it) that matches it (see there)
double frameRateHz();
void presentPaced(bool on);  // gx_bridge.cpp: V-Sync as the setting says (on) or off (the fast-loading run)
double viRate();           // current retrace rate in Hz
u32 viRetraceCount();      // retraces so far
u32 viXfbLines();          // lines the VI scans out (304 for letterboxed cinematics, 450 in game)
void setAudioSpeed(double speed, bool mute);  // hw.cpp: AI (audio) clock speed-up, output muted
void setDvdBoost(double boost);               // hw.cpp: disc reads that much faster
bool cinematicSkip();                         // hle_game.cpp: nothing drawn (fast-loading run, between skipped scenes)
bool playerFlying();                          // hle_game.cpp: the player's craft is flying (not paused / a cutscene / the menus)
std::string aiClockText();  // hw.cpp: perf lines - how late audio blocks came, blocks skipped (since the last call)
bool aiCatchUpPending();  // hw.cpp: an audio (AI) block is due and MusyX may take it (threads.cpp safepoint)
bool aiCatchUpStep();     // hw.cpp: start that block now if MusyX is ready for it
void setGameAspect(double aspect);  // hle_game.cpp: the game's camera aspect (widescreen)
// hw.cpp: a display copy to dest lands at this line of the VI's (front or back) frame buffer
bool viLocateCopy(u32 dest, u32 strideBytes, u32& line, u32& lines);
// hw.cpp: memory card images (the save importer, dolphin_import.cpp)
std::string cardImagePath(int slot);                       // the image file of slot A
bool cardCurrentImage(int slot, std::vector<u8>& out);     // the inserted card (false: none yet)
void cardDetach(int slot);  // the file was replaced: keep the game's later writes in memory only
void cardFlushNow();        // card writes not yet in the image file go there now (before quitting)
// main.cpp: start a new instance with the same arguments, then quit. The new instance goes
// straight into the game, or to the launcher with toLauncher (R2_LAUNCHER=1/0 in its environment).
void restartGame(bool toLauncher = false);
void resetGame(bool toLauncher = false);  // main.cpp: the menu's reset (card writes flushed, then restartGame)
// main.cpp: the window was closed or the menu's quit chosen: a save state being written and the
// memory card's last writes reach their files, then the process ends
[[noreturn]] void quitToDesktop();

// hle_game.cpp: the documentary / teaser player's state for its overlay (gfx/menu.cpp): progress
// bar while paused and for 2 s after a seek, the pause menu's rows under the mouse
struct MovieOverlay {
    bool active = false, paused = false;
    int pauseSel = 0;  // 0 CONTINUE, 1 BACK
    double curSec = 0.0, totalSec = 0.0;
    u64 lastActionTb = 0;  // the last seek, pause or continue
};
MovieOverlay movieOverlay();
bool movieFullscreenActive();             // a full-screen .movie plays (shown at 4:3)
void moviePauseMouse(int sel, bool click);  // gfx/menu.cpp: the pointer over a pause menu row
// hle_game.cpp: the mission's numbers against the best medal still within reach (setting
// medalProgress; drawn by gfx/menu.cpp)
struct MedalOverlay {
    enum State : int { Open, Met, Close, Lost };  // not there yet, fine, running out, missed
    struct Row {
        const char* label;
        char now[12], goal[12];
        State state;
    };
    bool active = false, paused = false;
    int tier = 0;      // the medal shown: 4 gold, 3 silver, 2 bronze (the pilot record's numbers)
    bool gone = false;  // not even bronze is left
    bool held = false;  // the pilot has that medal (or a better one) already
    int dropped = 0;    // the better medal that just went out of reach (for a few seconds)
    Row rows[6] = {};
};
MedalOverlay medalOverlay();
// hle_game.cpp: press B to skip (the hint in the corner)
struct CutsceneSkipOverlay {
    bool visible = false;
    float alpha = 1.f;
};
CutsceneSkipOverlay cutsceneSkipOverlay();
// hle_game.cpp: the audio commentary (hotkey HkCommentary pauses it)
struct CommentaryOverlay {
    bool active = false, paused = false;
    double secs = 0.0;  // since a commentary line started
};
CommentaryOverlay commentaryOverlay();
void commentaryToggle();  // hotkeys.cpp: pause / resume at the game's next frame
u16 mouseMenuPadButtons();  // hle_game.cpp: port 1's buttons from the mouse in the game's menus (hw.cpp)
int volumeSliderDragTarget();  // hle_game.cpp: the volume the mouse drags the slider to (0-127), -1 none

// hle_game.cpp: the game's own passcode unlocks (two flag words of its progress block, kept in
// its save), for the menu's cheats page
namespace unlocks {
enum Item : int { AllMissions, TechUpgrades, AceMode, ArtGallery, MusicHall, Documentary, Commentary, Credits, BlackWhite, Count };
const char* name(int item);
const char* help(int item);
int state(int item);          // 1 on, 0 off, -1 not known yet (the game has not run a frame)
void set(int item, bool on);  // applied at the game's next frame
}  // namespace unlocks

namespace mission {  // hle_game.cpp
bool retryAvailable();  // a mission is being played (its craft flying, not a cutscene): it can be retried
void retry();           // at the game's next frame: the mission ends and starts again (REPLAY MISSION)
// The bonus missions bought with points on sale again: the points back, their medals (and those
// medals' points) gone. At the game's next frame; refundResult() then says what happened.
void refundBonusMissions();
std::string refundResult();
}  // namespace mission

namespace gfx {
bool menuOpen();  // gfx/menu.cpp: the settings menu has the controls (the game sees idle pads)
float displayAspect();  // the shape of the picture the settings ask for (0: not known yet)
bool launcherShowing();  // gfx/menu.cpp: the launcher is up (the game has not started)
// gfx/touch.cpp: on-screen touch controls (Android): every SDL event, drawn inside a frame,
// merged into port 1's PADStatus (false: not in use)
void touchEvent(const void* sdlEvent);
void touchDraw();
bool touchApply(void* padStatus);
void setHudAnchoring(bool on);  // gfx/menu.cpp: widescreen HUD pieces at the screen edges (in flight)
void noteWidenedAspect(float aspect);  // gfx/menu.cpp: a projection aspect a camera was widened to
// gfx/gx_bridge.cpp: waits until the GX worker has handed Aurora every command so far. Call it on the game thread before
// an Aurora call that drains Aurora's FIFO (AuroraSet*): the worker is that FIFO's writer while a frame runs
void drainGxWorker();
void buttonIconsUpdate();  // gfx/button_icons.cpp: Xbox / PlayStation / Switch button prompts per the setting, controller and bindings
void buttonIconsNoteTexture(u32 fmt, u32 w, u32 h, const u8* data, u32 bytes);  // a bound texture (baked prompts)
void setMenuTiling(bool on);    // gfx/gx_bridge.cpp: widescreen menu backgrounds tiled into the sides
char buttonGlyphForGcB();  // gfx/button_icons.cpp: the face shown for GameCube B ('A'/'B'/'X'/'Y'; PlayStation 'x' 'o' 's' 't')
// gfx/menu.cpp: the mouse in the game's 640x480 menu layout, clicks and wheel since the last call
struct GameMouse {
    bool inside = false, moved = false, left = false, right = false;
    bool leftHeld = false, leftUp = false;  // the left button is down now / was let go (dragging)
    float x = 0.f, y = 0.f;
    int wheel = 0;  // +1 up, -1 down
};
GameMouse takeGameMouse();
}

namespace input {
void init(bool pads);  // pads: Aurora PAD (after the window exists); false = R2_INPUT script only
void poll();  // once per frame: Aurora pads/keyboard -> SI controller state
void rumble(int chan, u32 cmd);  // SI motor bits: 0 stop, 1 rumble, 2 hard stop
bool isPlayStation(int sdlGamepadType);  // an SDL_GamepadType of a PS3 / PS4 / PS5 controller
bool port1PlayStation();  // port 1's controller is a PlayStation one (as of the last poll; button prompts)
// the mouse was used after the controller (moved 3+ px, a button, the wheel), or no controller input yet;
// false from a controller button or a stick / trigger past half until the mouse is used again (mouse flying)
bool mouseOverPad();
bool isNintendoSwitch(int sdlGamepadType);  // a Switch Pro Controller or Joy-Cons
bool port1NintendoSwitch();  // port 1's controller is a Switch one (as of the last poll; button prompts)
bool isGameCube(int sdlGamepadType);  // a GameCube controller (on Nintendo's adapter, or Nintendo's USB one)
bool port1GameCube();  // port 1's controller is a GameCube one (as of the last poll; button prompts)
// the face button of port 1's controller that is GameCube A / B / X / Y (0-3) in the game's menus
// (settings menu_buttons: by the labels), an SDL_GamepadButton; -1 with the setting off
int menuFace(int gcButton);
// A joystick without a gamepad layout (input.cpp mapPlainJoysticks): isJoystick; whether its stick
// moves Red Two's menu's selection (not with a hat, which does: the stick can then be tried on the Controls
// page's meters); joystickInputLabel: "Button 11", "Axis 3 +", "Hat up" ("" for other controllers).
bool isJoystick(unsigned sdlJoystickId);
bool stickNavigates(unsigned sdlJoystickId);
std::string joystickInputLabel(unsigned sdlJoystickId, int sdlButton, int sdlAxis, int direction);
void joystickTestMove(int axis, int value, int button, unsigned char hat);  // (R2_JOYSTICK_TEST=<s>:hotas)
void bindingsReset();  // the controllers' bindings went back to Aurora's defaults: Red Two's on top again
bool port1EmulatedTriggers();  // port 1's controller's triggers are emulated (not a GameCube controller's)
// the settings' deadzone (round, rescaled) and sensitivity of the control stick or the C-stick; -1..1
void shapeStick(float& x, float& y, bool mainStick);
// The control stick (-1..1, as the controller reports it) as the game gets it: raw PADStatus
// values, which the game's own PADClamp then takes 15 off and limits to 72 (stick menu meter: the
// turn / pitch rate that gives in flight, 0..1 of the craft's maximum, in rateX / rateY).
void mainStickToGame(float x, float y, s8& rawX, s8& rawY, float* rateX = nullptr, float* rateY = nullptr);
// The C-stick likewise (PADClamp: 15 off, at most 59, 31 each on the diagonal); gameX / gameY: the
// fraction of its range the game reads (stick menu meter).
void cStickToGame(float x, float y, s8& rawX, s8& rawY, float* gameX = nullptr, float* gameY = nullptr);
// Port 1's triggers for the menu's trigger meter: how far each is pulled (0..1, from SDL), what
// the game gets (analog 0..255 after the travel curve; the click bit) and where the click sits on
// the travel (0: not on the trigger - the bumpers have it). 1: read; 0: no controller on port 1;
// -1: the input thread has the controllers (a device scan): keep the last reading.
struct TriggerView {
    float travel[2];
    u8 analog[2];
    bool click[2];
    float clickAt[2];
};
int port1Triggers(TriggerView& v);
// Half presses (issue #83): a key or button bound to a trigger's analog axis alone, at less than
// the full scale, presses the trigger part of the way without the click. halfPressScale: the
// binding scale that gives the game settings triggerHalf percent of the trigger's range;
// rescaleHalfPresses: the half presses of the keyboard and the ports' controllers to that scale
// (after the setting changed).
float halfPressScale();
bool isHalfPress(float bindingScale);
// R2_INPUT's KEY_ presses (test runs): true while the script holds that key (SDL scancode). Pushed key events don't
// change SDL's keyboard state, so the hotkeys and mod bindings (hotkeys.cpp heldKeys) ask this too.
bool scriptKeyHeld(int scancode);
void rescaleHalfPresses();
// The game thread may call SDL's controller API while this is held. Not held: the input thread
// is updating the controllers, maybe a device scan of seconds - use the previous state instead.
class JoystickAccess {
public:
    JoystickAccess();
    ~JoystickAccess();
    JoystickAccess(const JoystickAccess&) = delete;
    JoystickAccess& operator=(const JoystickAccess&) = delete;
    explicit operator bool() const { return m_held; }

private:
    bool m_held = false;
};
}  // namespace input

}  // namespace rt
