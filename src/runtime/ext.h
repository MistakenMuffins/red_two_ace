// Extension hooks (ext.cpp): generic places in the engine where tools plug in, the way mods use the Lua API.
//
// The engine calls the hooks at fixed points (a game frame, a retrace, the ImGui frame, a sound played, ...) and asks
// the queries where a tool may take something over (the keyboard, the pads, the boot). Tools - the debug tools, and
// any other optional part of the program - register on them from their own .cpp files with a Registrar, before main
// runs; the engine never names them. Built without them, every hook is empty: events do nothing, queries answer
// false / nothing, and no registered hotkey or settings row exists.
//
//   namespace { const rt::ext::Registrar reg([] { rt::ext::gameFrame.add(frame); rt::ext::draw.add(draw); }); }
//
// Events run their handlers in the order they were added. Every list is filled before main and only read after,
// so no lock is needed. Threads: each hook says where it is called from; handlers run there.
#pragma once
#include "ctx.h"

#include <array>
#include <string>
#include <type_traits>
#include <vector>

struct ImDrawList;
struct ImGuiIO;
struct lua_State;

namespace rt::freecam {
struct ToolKey;
struct ToolMouse;
struct ToolDraw;
}  // namespace rt::freecam

namespace rt::ext {

// A fixed-size list of handlers, constant-initialized (usable by registrars in any file, whatever their order).
template <class F, int N = 16>
struct List {
    F fns[N]{};
    int n = 0;
    void add(F f) {
        if constexpr (std::is_pointer_v<F>)
            if (!f) return;
        if (n < N) fns[n++] = f;
    }
    explicit operator bool() const { return n > 0; }
};
// Every handler runs.
template <class... A>
struct Event : List<void (*)(A...)> {
    void operator()(A... a) const {
        for (int i = 0; i < this->n; i++) this->fns[i](a...);
    }
};
// true when any handler answers true (false with none).
template <class... A>
struct Query : List<bool (*)(A...)> {
    bool operator()(A... a) const {
        for (int i = 0; i < this->n; i++)
            if (this->fns[i](a...)) return true;
        return false;
    }
};

// Runs its function at static initialization (a tool's file registers itself).
struct Registrar {
    explicit Registrar(void (*add)()) { add(); }
};

// --- lifecycle ----------------------------------------------------------------------------------------------------
// main thread (the guest's host thread), once: after the settings are loaded, before the window and the disc
extern Event<int, char**> startup;
// guest thread, every game frame (hle_GameFrameDelta), after the engine's own per-frame work: c is the game's
// context (a tool may call the game's functions with it), dt the frame's game seconds
extern Event<Ctx&, double> gameFrame;
// emulated retrace (main.cpp viFrameHook), every vblank
extern Event<> vblank;
// a save state was loaded (guest thread)
extern Event<> stateLoaded;
// the launcher opens (main thread, before its first frame)
extern Event<> launcherOpen;

// --- drawing (render thread, inside the ImGui frame) ----------------------------------------------------------------
// over the game, after the engine's own windows; menuOpen: the settings menu is open; launcher: it is the launcher
extern Event<bool, bool> draw;
// ImGui's fonts are set up (menuImGuiInit): a tool adds its own
extern Event<ImGuiIO&> fonts;
// Rows of the settings menu (gfx/menu_rows.h has the row widgets), at the end of a page's section
enum class Page : int {
    Launcher,  // the launcher's GAME page, under Start game
    InGame,    // the in-game menu's GAME page, under Reset game
    Gameplay,  // the GAMEPLAY page, at its end
    Graphics,  // the graphics rows, at their end
    Count
};
extern Event<> settingsRows[int(Page::Count)];
// Rects (fractions of the display: x0, y0, x1, y1) of a tool's windows over the game: the mouse over them is theirs, not
// the free camera's (gfx/menu.cpp adds them to the mod toolbars' rects)
extern Event<std::vector<std::array<float, 4>>&> overlayRects;
// Lines shown top left over the game (under the frame rate): each provider adds its text ("" nothing)
extern List<std::string (*)()> statusText;
std::string statusLines();  // every provider's text, one line each ("" none)

// --- input ----------------------------------------------------------------------------------------------------------
// A hotkey registered by name (hotkeys.cpp, the Controls page's HOTKEYS): saved in settings.ini as
// hotkey_<name>_pad / hotkey_<name>_keys, like the built-in ones. enabled (optional): false hides it and leaves its
// keys to the game. keepWithCamKeys: it still fires while the free camera has the keyboard.
struct Hotkey {
    const char* name = nullptr;   // settings.ini name, e.g. "screenshot"
    const char* label = nullptr;  // the Controls page's row, e.g. "Debug overlay"
    const char* keys = "";        // default keys (SDL names, " + " between), "" none
    const char* pad = "";         // default controller buttons, "" none
    void (*fire)() = nullptr;     // the presented-frame thread (hotkeys::tick)
    bool (*enabled)() = nullptr;
    bool keepWithCamKeys = false;
};
extern List<Hotkey, 32> hotkeys;
// Something has the keyboard (a text field over the game): hotkeys, mod bindings and editor keys stay quiet
extern Query<> typing;
// A window over the game wants the mouse and the controller's menu buttons (mouse flight, mod GUIs give way)
extern Query<> pointerTaken;
// Scripted pad presses (input thread, each poll): a tool adds buttons (GameCube bits, PAD_BUTTON_*) and triggers
struct PadPress {
    u32 buttons = 0;
    u8 trigL = 0, trigR = 0;
};
extern Event<PadPress&> padScript;
// The controllers this poll (input thread): port 1's buttons (GameCube bits; 0 without a controller)
extern Event<u16> padPoll;
// A full-screen picture covers the game (any thread): the game sees idle controllers and gets no mouse
extern Query<> screenTaken;

// --- queries --------------------------------------------------------------------------------------------------------
// Developer mode (game.is_developer(), mod.json "developer" mods, the developer-only debug views): off unless a tool
// that provides it is built in and turned on
extern Query<> developer;
// A logger switch by name (an R2_*_LOG variable's name or a logger key): envFlag (main.cpp) and the engine's own
// periodic loggers ask; false unless a tool turns it on
extern Query<const char*> logFlag;
// A tool boots past the intro, the logos, the launcher and the menus (hle_game.cpp, gx_bridge.cpp, the tools' own)
extern Query<> bootShortcut;
// A level to start from the front end (lua_menu.cpp), once: -1 none
extern List<int (*)()> launchLevel;
int takeLaunchLevel();
// One-shot requests between parts that do not know each other: request(name) sets it, takeRequest(name) answers
// once (any thread)
void request(const char* name);
bool takeRequest(const char* name);

// --- game events (guest thread; observe only) -----------------------------------------------------------------------
// a sound started: kind 0 sound effect, 1 music track, 2 song command (group << 16 | song), 3 voice line; lr the
// caller; extra the call's other arguments as text (or nullptr)
extern Event<int, u32, u32, const char*> sound;
// The mission script ran a trigger list (ScriptRun). first: the list's first run; before: its first kScriptWords
// words before the run (nullptr unless watchingScripts asked for them); fired: triggers whose enabled byte went 1 -> 0
constexpr int kScriptWords = 64;
struct FiredTrigger {
    int index;
    u32 off;
    std::string records;  // " C11(0201) | A54(0102 ...)"
};
struct ScriptRun {
    u32 list, lr, r4, r5, r6, result;
    bool first;
    const u32* before;
    const FiredTrigger* fired;
    int firedCount;
};
extern Event<const ScriptRun&> scriptRun;
extern Query<> watchingScripts;   // the before words and the fired triggers are wanted (costs a list walk)
extern Query<u32> holdScript;     // this run of a list that ran before is skipped (the scripts are paused)
// CameraSetup (view r3, matrix r4, aspect, vertical fov, caller), after the engine's own changes
extern Event<u32, u32, double, double, u32> cameraSetup;
extern Query<> watchingCameras;   // cameraSetup is wanted this frame
// CraftDestroy's craft (before the game's code)
extern Event<u32> craftDestroy;
// WeaponInit (craft, weapon, slot), after the game's code
extern Event<u32, u32, u32> weaponInit;
// AreaTriggerUpdate: object, its position pointer, its trigger list and the list's words before the call (n words;
// nullptr when no one watches), after the game's code
extern Event<u32, u32, u32, const u32*, int> areaTriggers;
extern Query<> watchingAreaTriggers;
// StatsObjectAdded (added) / StatsObjectDestroyed: the call's registers, before the game's code
extern Event<Ctx&, bool> statsObject;
// a hit by the player (ObjectDamage / CraftHitIgnored), after the game's code
struct PlayerHit {
    u32 obj, hit, objTeam, myTeam;
    s32 hpBefore, hpAfter, result;
    bool craft;         // CraftHitIgnored (a craft's hit test) rather than ObjectDamage
    bool friendlyFire;  // the friendly fire cheat let it through
};
extern Event<const PlayerHit&> playerHit;
// the heap's MEM1 blocks handed out / freed (HeapAllocFrom / HeapFree)
extern Event<Ctx&, u32, u32> heapAlloc;  // c, block, size
extern Event<Ctx&, u32> heapFree;        // c, block
// AiGunUpdate's gun / WorldHitEffect (a shot hit the ground or water)
extern Event<u32> aiGunUpdate;
extern Event<> worldHit;
// something went wrong that a developer should see at once: its kind ("Lua", "gun list", "heap") and one line about it
// (the details are in the session log). Any thread
extern Event<const char*, const char*> problem;

// --- providers ------------------------------------------------------------------------------------------------------
// A name for an object kind (vtable, class id), e.g. from a names file: "" unknown
extern List<std::string (*)(u32, u32)> objectNames;
std::string objectName(u32 vtable, u32 cls);
// A voice line's subtitle edited and not yet saved where the subtitles mod reads it (lua_voice.cpp info.edit)
struct VoiceEdit {
    std::string text, speaker, lang;
    double secs = 0;
};
extern Query<unsigned, VoiceEdit&> voiceEdit;
// Lua: functions bound into a new state after the engine's own (before the mods load) / every mod loaded
extern Event<lua_State*> luaBind;
extern Event<> luaStarted;

// --- the camera (camera_api.h) and the free cam (free_cam.h) ----------------------------------------------------------
// game thread, while the camera API has the view and is in charge (cam::active): a controller moves it (real seconds
// since the last frame, the player's craft). The free cam is one.
extern Event<double, u32> camInput;
// game thread, after the controller, before the view is eased and shown: tools' own work (pick lists, objects moved)
extern Event<Ctx&, double, u32> camToolFrame;
// event thread, the free cam's input layer: a key or mouse event for a tool before the free cam's own (true: taken)
extern Query<const freecam::ToolKey&> camToolKey;
extern Query<const freecam::ToolMouse&> camToolMouse;
// render thread, inside the free cam's draw: tools draw in the world with its view and use its pointer and click
extern Event<freecam::ToolDraw&> camToolDraw;
// render thread, at the end of the free cam's panel: a tool's rows
extern Event<> camPanelRows;
// A tool's keyboard keys (cam_keys.h): matched like the free cam's (Blender rules), listed on the Controls page under
// their section, saved in settings.ini as <group>_key_<name>
struct ViewKey {
    const char* group = "";    // settings.ini prefix, e.g. "editor"
    const char* section = "";  // the Controls page's heading, e.g. "LEVEL EDITOR"
    const char* name = "";     // e.g. "grab"
    const char* label = "";    // the row, e.g. "Move the selected object"
    const char* keys = "";     // default (SDL names, " + " between)
};
extern List<ViewKey, 48> viewKeys;

// --- custom cutscenes (cutscene.cpp; game thread unless named) ------------------------------------------------------
// a cutscene is about to play (before its first scene): tools put back what they moved
extern Event<> cutsceneBegin;
// it ended (skipped: B, START, Esc, cutscene.stop)
extern Event<bool> cutsceneEnd;
// every game frame, after the cutscene player's own work (inMission false: no mission now, the level's tools let go)
extern Event<Ctx&, bool> cutsceneFrame;
// render thread (cutscene::drawBars): a tool wants the letterbox bars and TEXT overlays drawn at w x h too (true: w, h
// set); it gets them as their own draw list
extern Query<float&, float&> overlayWanted;
extern Event<const ImDrawList&, float, float> overlayDrawn;

// --- the frame clock, the sound, the picture --------------------------------------------------------------------------
// guest thread (hle_GameFrameDelta): a tool sets the frame's game seconds (true: seconds set), e.g. a fixed clock
extern Query<double&> frameStep;
// the game's sound is silent now (hle_GameFrameDelta's audio speed)
extern Query<> muteGame;
// audio thread (audio.cpp push), while mixWanted answers true: the speakers' stereo mix (s16 interleaved), frames, rate
extern Query<> mixWanted;
extern Event<const short*, unsigned, unsigned> audioMix;
// game thread, GameFrame's FrameEnd? (hle_FrameEnd: its flight path's world draw is done, the frame not shown yet;
// c.lr says from where; a handler leaves c as it found it): a tool may draw the world a second time from another
// camera (gfx/gx_bridge.h kSecondViewMagic)
extern Event<Ctx&> frameEnd;
// the world is being drawn a second time now (contrails don't fade twice, models keep their full detail)
extern Query<> secondView;
// game thread, at the bridge's second-view markers: a tool opens an offscreen pass for it (true: opened) and closes it
// (opened: what the open answered); without one the second view's draws are dropped
extern Query<> secondViewOpen;
extern Event<bool> secondViewClose;
// gx_bridge.cpp: a display copy into a shown frame buffer (the EFB holds that part of the picture until it): its
// source x, y, size, the VI's line it lands on and the VI's lines, and whether it completes the frame
struct DisplayCopy {
    unsigned x = 0, y = 0, w = 0, h = 0, line = 0, lines = 0;
    bool completes = false;
};
extern Event<const DisplayCopy&> displayCopy;

// --- the level editor -----------------------------------------------------------------------------------------------
// The level editor is built in (its tools registered): custom levels open in edit mode only then
extern Query<> editorPresent;
// A tool's screen covers the game's pause screen (any thread): the pause menu's texts and row dots are not drawn
// (hle_game.cpp), its rows take no presses (input.cpp), its mouse is off, mod windows show over it (lua_hud.cpp)
extern Query<> pauseCovered;

}  // namespace rt::ext
