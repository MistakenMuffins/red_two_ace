// Player settings: settings.ini in the user folder (mods::userDir), edited in the in-game menu (F1 or the
// controller's Back/Select button, see gfx/menu.cpp). Automated runs (R2_BACKGROUND,
// R2_HEADLESS, R2_INPUT) neither read nor write the file; R2_SET="key=value;..." overrides
// any setting for them (and for the player's own runs).
#pragma once
#include <map>
#include <string>

namespace rt::settings {

enum class Resolution : int { Window = 0, X1, X2, X3, X4K, X5K, X8K, Count };  // internal (EFB) resolution
// settings.ini keeps the numbers of the old list: 0 4:3, 1 16:9, 2 16:10, 3 21:9, 4 32:9, 5 match
// the window, 6 48:9 (three 16:9 screens side by side)
enum class Aspect : int { R4_3 = 0, R16_9, R16_10, R21_9, R32_9, R48_9, Window, Count };
// The window's size at start (launcher: SCREEN > Window size; gfx/gx_bridge.cpp windowStartSize).
// Default: Red Two's own 4:3 window (1280x960, smaller on short screens); the rest common 16:9
// sizes, shrunk to fit the screen. settings.ini: window_size=0..5
enum class WindowSize : int { Default = 0, W720, W900, W1080, W1440, W2160, Count };
// gyro aiming (gyro.cpp): when the controller's gyro steers. Held / Paused / Toggle use gyroButton.
enum class GyroMode : int { Off = 0, Always, Held, Toggle, Paused, Count };
// mouse flying (mouse_flight.cpp): Stick = the mouse moves a cursor whose distance from the
// middle is the stick's deflection; Move = mouse movement is a turn rate. settings.ini:
// mouse_mode=off|stick|move|aim; Aim = the mouse moves an aim point, the craft steers to it and
// the lasers fire at it
enum class MouseMode : int { Off = 0, Stick, Move, Aim, Count };

// The widest aspect rendered (52:9: three 16:9 screens with bezel correction, issue #43); a wider
// window gets bars at the sides. Until 2026-11-30 it was 21:9: the Battle of Hoth intro at 32:9
// stopped with "FATAL VM ERROR: Out of ARAM memory", which was the heightmap terrain's span table
// overflowing (found the next day at 21:9 in the cockpit; hle_TerrainRows).
inline constexpr float kMaxAspect = 52.f / 9.f;

// The game's button prompts (gfx/button_icons.cpp): Auto shows PlayStation symbols while port 1's
// controller is a PlayStation one, Switch letters with a Switch one and Xbox buttons otherwise;
// Xbox / PlayStation / Switch always those; GameCube the game's own. settings.ini:
// button_prompts=auto|xbox|playstation|switch|gamecube (the older xbox_buttons=1/0 reads as auto /
// gamecube).
enum class ButtonPrompts : int { Auto = 0, Xbox, PlayStation, Switch, GameCube, Count };

// How the craft's turn and pitch rate follow the control stick (input.cpp mainStickToGame):
// Smooth grows with the deflection to the power 1.5, Linear in proportion, GameCube is the game's
// own curve (half rate up to 80% of the stick, then three times as steep). settings.ini:
// stick_curve=smooth|linear|gamecube
// Mouse aiming (gyro.cpp): off, the mouse's movement turns the craft, or it moves a free crosshair
// the craft turns toward and fires at. settings.ini: mouse_aim=0|1|2
enum class MouseAim : int { Off = 0, Steer, Crosshair, Count };

// The medal progress panel (hle_game.cpp medalFrame, gfx/menu.cpp): never, on the pause screen, or in
// flight too. settings.ini: medal_progress=off|paused|always
enum class MedalProgress : int { Off = 0, Paused, Always, Count };

enum class StickCurve : int { Smooth = 0, Linear, GameCube, Count };

// Sound output (audio.cpp): Auto follows the default device's channels (the system's speaker
// setup); 5.1 / 7.1 play the game's Pro Logic II surround on speakers of their own, stereo plays
// it matrix-encoded (a receiver's Pro Logic II decoder unfolds it). settings.ini:
// speakers=auto|stereo|5.1|7.1
enum class Speakers : int { Auto = 0, Stereo, Surround51, Surround71, Count };


struct Settings {
    // start: the launcher (the settings menu before the game boots, gfx/menu.cpp) or straight
    // into the game. On until the player turns it off; --launcher / R2_LAUNCHER=1 show it anyway.
    bool launcher = true;
    // Discord Rich Presence (discord.cpp): the player's Discord profile shows the mission and what
    // they are doing in it, through the Discord app on this computer. Off: nothing goes to Discord.
    bool discordPresence = true;
    // Online co-op (coop.cpp; the game's MULTIPLAYER screens, coop_menu.cpp): the name the partner sees, whether a hosted game is in the list of
    // open ones, whether a direct connection may be used (faster, but each player's address reaches the other's
    // machine; else only the private relay)
    std::string coopName = "Wingman";
    bool coopListed = false, coopDirect = false;
    bool coopSpectators = false;   // a hosted game allows spectators (menus\multiplayer.lua; no one can watch yet)
    bool coopShowPosition = true;  // the 3D arrow, name and distance at the partner's craft (gfx/menu.cpp)
    // The game disc image chosen in the launcher (its disc page): used at every start unless
    // --disc gives another; empty or unusable: found next to the program, else asked for.
    std::string discPath;
    // Other games' files, chosen in the launcher (GAME > Game paths; game_paths.h): the player's own
    // Rebel Strike disc image (USA, GLRE64) and Rogue Squadron 3D (PC) install folder. Read only;
    // mods that use those games' assets get them from here. Empty: not set.
    std::string rsDiscPath;
    std::string rs1Folder;
    // display
    bool fullscreen = false;
    // Fullscreen for this session only, not saved: started from RecompLauncher's Big Picture mode
    // (RECOMPLAUNCHER_MODE=bigpicture) with the setting off. F11 or the menu's Fullscreen row ends it
    // (and saves the player's choice). fullscreenNow() is what the window does.
    bool fullscreenSession = false;
    WindowSize windowSize = WindowSize::Default;  // the window's size at start (not fullscreen)
    Resolution resolution = Resolution::Window;
    Aspect aspect = Aspect::R4_3;
    bool hudEdges = true;  // widescreen: the flight HUD at the screen edges
    bool tileMenus = true;  // widescreen: menu backgrounds continue into the sides
    bool cinemaBars = false;  // widescreen: letterboxed cinematics keep their 2.1:1 frame with bars (gfx/menu.cpp)
    // widescreen: letterboxed cinematics fill the screen and get black bars top and bottom (a 2.39:1 frame, or wider on
    // screens wider than 2:1), so wide screens still get cinema bars. Wins over cinemaBars (gfx/menu.cpp drawCinemaBars;
    // To DO 12-15-26 item 4, 2026-12-05)
    bool cinemaBarsWide = false;
    // The game's own dither: a screen-space texture blended over every frame, sized for 640x480;
    // above that it shows as a coarse grid (the Hoth sky). Off like Dolphin's "Disable Dithering" code.
    bool gameDither = false;
    // Two-player split screen: 0 Vertical (side by side), 1 Horizontal (one above the other). Launcher DISPLAY >
    // SCREEN (2026-12-21); a setting only so far, the split-screen engine reads it once it is wired in.
    int splitScreen = 0;
    int fps = 60;  // 60, 90, 120 or 144: the emulated retrace rate
    // V-Sync: frames are shown in step with the display's refresh (WebGPU's FIFO present mode).
    // Off: the newest frame is shown at the next refresh without waiting (mailbox; no tearing in
    // a window or borderless fullscreen), as before. The game paces itself on its emulated retrace
    // either way; with V-Sync on a frame rate above the display's refresh waits for it.
    bool vsync = false;
    bool showFps = false;
    // friendly fire (object_track.cpp's ObjectDamage / CraftHitIgnored hooks): the player's shots
    // harm the player's own side too
    bool friendlyFire = false;
    // the game's laser auto-aim (hle_game.cpp LaserAutoAim: bolts bent up to 1 deg onto a target):
    // off = shots go where the craft points. Lua: options.get/set("auto_aim") (lua_profile.cpp).
    bool autoAim = true;
    // Original game bugs (F1 GAMEPLAY "ORIGINAL GAME BUGS"; on = fixed, off = as the game shipped).
    // Homing missiles and torpedoes chase only the other side: a locked target with the craft's own team
    // tag or the neutral tag is dropped (hle_game.cpp HomingTargetTrack; To DO 12-15 D).
    bool fixMissileTargets = true;
    // The Maw's lava throws the game's white water splashes: orange splashes on any lava plane (liquid.cpp).
    bool fixLavaSplashes = true;
    // Ship self-shadows: the game's 8-bit depth test with no bias drew dark stripes over lit panels (the A-wing's fins,
    // BUGS-AND-FIXES 4.z): the test moved toward the sun by shadows.json "ship_bias" (hle_game.cpp ShadowMatrices)
    bool fixShadowStripes = true;
    // Laser bolts that hit something were cut flat and gone a frame or two after the hit: the streak runs into the hit
    // point instead (bolt_end.cpp LaserBoltUpdate, BUGS-AND-FIXES 2.67)
    bool fixBoltCutoff = true;
    // Capital ships aimed at their model's bounding-sphere centre, empty space on the frigates (lasers and missiles
    // went past it): enemies aim at the middle of the thickest part of the hull (object_track.cpp ObjectAimPoint)
    bool fixCapitalAim = true;
    // Sound Settings with STEREO on: opening a volume slider hid RESTORE DEFAULTS (lua_menu.cpp sliderEnterFix, 1.1)
    bool fixSoundMenu = true;
    // Multisample anti-aliasing: 1 (off) or 4 samples (WebGPU allows no other count); Aurora sets
    // it up when it starts, so a change applies from the next start
    int msaa = 1;
    // Anisotropic filtering forced on mipmapped, filtered textures: 1 (off: the game's own), 2, 4,
    // 8 or 16 (Aurora patch 0030; applies at once)
    int anisotropy = 1;
    // While a shader compiles, a generic one (Aurora's ubershader) draws the object instead of it
    // being skipped (Dolphin's hybrid ubershaders). Without it a shader never seen before on this
    // PC skips its objects for a few frames: flicker all through a first playthrough (issue #7).
    // On by default (since 1.2): its pipelines take ~20 s to compile once (8 workers here), then
    // load from the cache in under a second. Off on a Steam Deck's first start (slower to compile
    // there) and in automated runs (their shader cache stays as it was).
    bool ubershaders = true;
    // Every shader in the cache compiled before the game starts ("PREPARING SHADERS",
    // gx_bridge.cpp precompileShaders). Off: the game starts at once and they compile while it
    // runs (objects whose shader is not ready yet are skipped for a few frames: pop-in).
    bool precompileShaders = true;
    // SteamOS: the CPU governor "performance" while the game runs, the one found at start again
    // when it quits (cpu_speed.cpp; a Steam Deck otherwise held the cores at 2.4 GHz)
    bool fullCpuSpeed = true;
    // audio
    int volume = 100;            // master volume, 0..100 (output gain (volume/100)^2)
    bool backgroundAudio = true;  // keep playing while the window is in the background
    Speakers speakers = Speakers::Auto;
    // game
    bool skipLogos = false;      // boot straight past the legal screen, intro and logos
    bool skipCutscenes = false;  // B (or Start) skips the opening crawl and in-game cutscenes
    // B in the hangar's launch also skips the mission's opening cutscene and fly-in, straight to flying. Off: the
    // launch alone, the mission's cutscene plays (hle_game.cpp, the skip ends when the hangar level is left)
    bool completeSkip = true;
    // the results screen's mission time (and the medal) without the time cutscenes took - the game's
    // own clock runs through them (hle_game.cpp hle_MissionResults; issue #64)
    bool missionTimeNoCutscenes = false;
    MedalProgress medalProgress = MedalProgress::Off;  // the mission's numbers against the medals'
    bool objectivePull = true;  // missions turn the craft back toward the objective (hle_game.cpp objectivePullFrame)
    bool finishVoices = false;  // a scene starting does not cut off the line being spoken (hle_SceneStart)
    // a cutscene holds its last frame until its voice line is done (at most 5 s; the game cut Endor's lines):
    // scene_voice_hold.cpp
    bool cutsceneVoiceHold = true;
    // Lua mods' windows and toolbars (ui.window / ui.toolbar) can be dragged around by their title (a toolbar by its
    // frame); where they were left is kept in gui_positions.ini (lua_play.cpp). Off: every GUI stays at its anchor.
    bool guiDrag = false;
    // The level editor's compact windows and toolbars (ui.window / ui.toolbar density = "compact"): their size in %
    // (75, 100, 125, 150). settings.ini editor_ui. Other mods' GUIs keep their own size.
    int editorUiPct = 100;
    // the game's language (lang.h): settings.ini language=en / es / fr / de / it / pt; texts from text\<code>.lua
    std::string language = "en";
    // Disc reads at 200 MB/s instead of the drive's 3 MB/s (Dolphin's "Speed up Disc Transfer
    // Rate"): the hangar + Battle of Hoth load read ~50 MiB, ~16 s of it waiting on the drive.
    // Automated runs default to the drive's speed (their input scripts are timed for it).
    bool fastDisc = true;
    // cheats
    bool invincible = false;
    bool infiniteLives = false;
    bool infiniteAmmo = false;  // secondary weapons: torpedoes, bombs, missiles
    bool perfectStats = false;  // mission results: 0:01, every enemy, 100%, nothing lost (hle_game.cpp)
    bool allCraft = false;      // every craft a mission allows in its hangar (passcodes and medals; hle_game.cpp)
    // RetroAchievements (achievements.cpp): softcore only. The account's name and its login token
    // (from logging in with the password in the menu, or Dolphin's RetroAchievements.ini); the
    // password itself is never stored.
    bool achievements = false;
    std::string raUser, raToken;
    bool raNotifications = true;  // pop-ups for unlocks, leaderboards, the game's progress
    bool raEncore = false;        // achievements already unlocked can trigger (and pop up) again
    // mods
    bool customTextures = true;  // texture packs in the textures folder (Dolphin's format; mods.cpp)
    bool prefetchTextures = true;  // the packs loaded into memory up front (Dolphin's prefetch)
    // A folder anywhere (picked in the MODS page's folder browser) whose texture packs load too,
    // besides Red Two's own textures folder: e.g. a pack unpacked in ~/Downloads. Empty: none.
    std::string texturesFolder;
    // controls
    ButtonPrompts buttonPrompts = ButtonPrompts::Auto;  // the game's on-screen button prompts (gfx/button_icons.cpp)
    // Controller sticks (input.cpp shapeStick): a round deadzone in % of the stick's travel that
    // the output rescales from (both sticks), and the control stick's sensitivity in % (output =
    // input x sensitivity, clamped: above 100 full deflection comes sooner, below it never does)
    int stickDeadzone = 15;      // 0..50 (the control stick; the C-stick has its own)
    int cStickDeadzone = 15;     // 0..50
    int cStickSensitivity = 100;  // 25..200
    // The triggers' clicks (full boost / full brake) on LB / RB, the triggers analog only, Z from
    // RB to the right stick click (input.cpp placeClicks: the controllers' bindings)
    bool bumperClicks = false;
    // The half-press bindings (Controls > L / R TRIGGER HALF, issue #83: Tatooine Training's brake
    // lesson wants the trigger squeezed gently, which a key could not): percent of the trigger's
    // analog range up to the click that they give the game (kTriggerHalfMin-kTriggerHalfMax)
    int triggerHalf = 50;
    // R TRIGGER HALF tapped twice quickly on the keyboard: the second press is the full R trigger, click
    // and all, while held (closes the S-foils; input.cpp halfDoubleTap)
    bool halfDoubleTap = false;
    bool invertY = false;  // in flight: stick up climbs (issue #59)
    // A GameCube controller in Red Two's menus: B (its left face button) goes back and X (the right
    // one) clears, as GameCube menus do; off, they work by position like other controllers' B / X
    bool gcMenuBBack = false;
    // The game's own menus (front end, hangar, pause screen, cutscenes) read a controller's face
    // buttons by their labels, whatever the controls are bound to for flight (input.cpp; issue #85)
    bool menuButtons = true;
    int stickSensitivity = 100;  // 25..200
    StickCurve stickCurve = StickCurve::GameCube;  // the game's own response (the user's call, 2026-11-25)
    // Gyro aiming (gyro.cpp): turning and tilting the controller (the Steam Deck itself, a
    // DualSense, a Switch Pro Controller) steers the craft in flight, on top of the stick. The
    // button is an SDL gamepad button name (misc3 is the Deck's left stick touch; "touch" a finger
    // on a touchpad); on a controller without it the gyro uses the first of misc3, touch and
    // leftstick it has. Sensitivities are percent (100: the craft turns as far as the controller).
    GyroMode gyroMode = GyroMode::Off;
    std::string gyroButton = "misc3";
    int gyroSpeedX = 100, gyroSpeedY = 100;
    bool gyroInvertY = false;
    // Mouse aiming (gyro.cpp): in flight the pointer is locked to the window and moving the mouse
    // turns the craft (as far as the mouse moved, at mouseSpeed percent), the left button fires
    // (A) and the right one the secondary weapon (B). Off in menus, cutscenes and the pause screen.
    // Crosshair: the mouse moves the game's crosshair over the screen instead, the craft turns
    // toward it (the further out the faster) and fires at it (hle_game.cpp "free crosshair").
    MouseAim mouseAim = MouseAim::Off;
    int mouseSpeed = 100;      // percent (kGyroSpeedMin-kGyroSpeedMax)
    bool mouseInvertY = false;  // off: mouse up = nose up
    // What the mouse's buttons press while mouse aiming steers (issue #81), by kMouseButtonNames:
    // a GameCube control's name from kMouseTargets ("" none)
    std::string mouseButtons[5] = {"a", "b", "", "", ""};
    // Mouse flying (mouse_flight.cpp): in flight the mouse steers (pointer locked to the window)
    // on top of the stick; sensitivity in percent (the buttons: pad bindings, Controls page)
    MouseMode mouseMode = MouseMode::Off;
    int mouseSensitivity = 57;  // kMouseSensitivityMin..Max
    // (mouseInvertY above: shared by mouse aiming and mouse flying)
    // mouse aim: how hard the craft turns toward the crosshair (100% = full turn rate at 12
    // degrees off the nose; 200% = at 6 degrees)
    int mouseFollow = 134;  // kMouseFollowMin..Max
    // save states (savestate.cpp): the slot the hotkeys use, and the hotkeys (hotkeys.cpp), each a
    // combination held together: controller buttons by SDL name, keys by SDL key name, " + "
    // between them; empty = none
    int stateSlot = 1;
    std::string hotkeyPad[7] = {"back + rightshoulder", "back + leftshoulder", "back + dpright", "back + dpleft", "back + dpup",
                                "leftstick", ""};
    std::string hotkeyKeys[7] = {"F5", "F8", "F7", "F6", "F9", "C", "PrintScreen"};
    // Settings of the program's optional parts (ext.h tools, their hotkeys: hotkey_<name>_pad / _keys), and any
    // other key settings.ini has that this list does not know: kept as read, written back as they are
    std::map<std::string, std::string> extra;
};
// hotkey actions (the index into hotkeyPad / hotkeyKeys)
// (HkToggleTextures: texture packs hidden / shown at once, mods.cpp toggleTexturesShown;
// HkCommentary: the audio commentary paused / resumed, hle_game.cpp;
// HkScreenshot: the game's picture as a PNG in <user folder>\screenshots - screenshot.cpp. Hotkeys registered by
// name (ext.h Hotkey) come after these: hotkeys.h kExtAction.)
enum HotkeyAction : int { HkSaveState = 0, HkLoadState, HkNextSlot, HkPrevSlot, HkToggleTextures, HkCommentary, HkScreenshot, HkCount };
const char* hotkeyDefault(int action, bool pad);

Settings& get();
// A pilot name as the partner can be sent it: plain letters, 16 at most, "Wingman" for none
std::string cleanPilotName(const std::string& name);
// An extra setting (Settings::extra) by its settings.ini key, def when it is not set; set changes it (save() writes it)
std::string extraValue(const std::string& key, const std::string& def = "");
void setExtra(const std::string& key, const std::string& value);
void load();  // once at startup, before anything reads the settings
bool save();  // after a change in the menu (no-op for automated runs); false: the file could not be written
inline bool fullscreenNow() { return get().fullscreen || get().fullscreenSession; }
std::string summary();  // every setting on one line (the session log)

const char* resolutionName(Resolution r);
const char* windowSizeName(WindowSize w);  // the menu's name
bool windowSizePixels(WindowSize w, int& width, int& height);  // false: Default (Red Two's own size)
const char* aspectName(Aspect a);
const char* buttonPromptsName(ButtonPrompts p);  // as settings.ini writes it
const char* gyroModeName(GyroMode m);       // English (the session log)
const char* speakersName(Speakers s);  // as settings.ini writes it
const char* medalProgressName(MedalProgress m);  // as settings.ini writes it
const char* stickCurveName(StickCurve c);  // as settings.ini writes it
inline constexpr int kGyroSpeedMin = 10, kGyroSpeedMax = 400;
inline constexpr int kTriggerHalfMin = 10, kTriggerHalfMax = 90;
// the mouse buttons settings.ini names (mouse_<name>), in mouseButtons' order: SDL's left, right,
// middle, X1 (back) and X2 (forward)
inline constexpr const char* kMouseButtonNames[5] = {"left", "right", "middle", "back", "forward"};
// what a mouse button can press, by its name in settings.ini, and its label in the menu ("" none)
struct MouseTarget {
    const char* name;
    const char* label;
};
inline constexpr MouseTarget kMouseTargets[] = {
    {"", "NOTHING"},   {"a", "A"},         {"b", "B"},           {"x", "X"},           {"y", "Y"},
    {"z", "Z"},        {"l", "L"},         {"r", "R"},           {"lhalf", "L HALF"},  {"rhalf", "R HALF"},
    {"start", "START"}, {"up", "D-PAD UP"}, {"down", "D-PAD DOWN"}, {"left", "D-PAD LEFT"}, {"right", "D-PAD RIGHT"},
};
inline constexpr int kMouseSensitivityMin = 10, kMouseSensitivityMax = 400;
inline constexpr int kMouseFollowMin = 25, kMouseFollowMax = 400;
const char* mouseModeName(MouseMode m);   // as settings.ini writes it
float resolutionScale(Resolution r);  // Aurora frame buffer scale; 0 = the window's own size
float aspectValue(Aspect a);          // width / height (4:3 = the game's own); -1 = the window's
inline constexpr int kFpsChoices[] = {60, 90, 120, 144};

}  // namespace rt::settings
