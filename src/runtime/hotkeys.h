// Hotkeys: actions on a combination of controller buttons or keys held together (Back + RB
// saves a state, Back + LB loads it, ...). Bindings live in settings (hotkeyPad / hotkeyKeys).
#pragma once
#include <string>

namespace rt::hotkeys {

void tick();  // once per presented frame (guest thread): fire the actions whose buttons went down
// The game sees no buttons or triggers now: a hotkey's modifier (a button in a combination that
// plays no GameCube control, e.g. Back) is held, or a combination just fired and is still down.
bool muteGame();

std::string label(int action, bool pad);  // "BACK + RB", "F5", "-" for none
// The hotkeys the Controls page lists: actions 0 .. count() - 1, the built-in ones (settings::HotkeyAction) and then
// the ones registered by name (ext.h Hotkey). name: the row's text; shown: false while a registered one is switched off.
int count();
const char* name(int action);
bool shown(int action);
// a registered hotkey's keys by its name ("" none): "Left Ctrl + Left Shift + V"
std::string keysOf(const char* hotkeyName);

// the settings menu's capture: hold the buttons (or keys), then let go
void captureStart(int action, bool pad);
void captureTick();     // while capturing (menu draw)
bool capturing();
int captureAction();    // the action being captured, -1 none
void captureCancel();
void clear(int action, bool pad);
void resetDefaults(bool pad);  // (the mod inputs too)

// Mod inputs: every binding a Lua mod made (input.bind, lua_play.cpp), with the mod's default and
// the player's own choice. Kept in <user folder>\mod_inputs.txt, so the Controls page lists them
// (MOD INPUTS) even before the mods have loaded. Action kModAction + i is mod input i for
// captureStart / captureAction / label / clear.
constexpr int kModAction = 1000;
int modInputCount();
std::string modInputLabel(int i);  // what it does ("Open the ship swap panel"), else its name
std::string modInputMod(int i);    // the mod's name ("ship_swap")
// The controller buttons held now are not the game's until each is let go (a mod's panel closing on A
// or B: the button that closed it must not also fire a laser or a missile when the game goes on).
void muteHeldPad();
bool modInputsKnown();            // false until Lua has started (in the launcher): "loaded" means nothing yet
bool modInputLoaded(int i);        // a mod loaded now has it
// a mod input's keys and controller buttons in use by its binding name (the player's choice, else the mod's
// default; "" none): false when it isn't known yet (Lua input.get_key, 2026-12-20)
bool modInputKeys(const std::string& name, std::string& keys, std::string& pad);

// The camera's keys (cam_keys.h, Controls > FREE CAM and the tools' sections): action kCamKeyAction + i is camera key i
// for captureStart (keyboard only) / captureAction / label / clear.
constexpr int kCamKeyAction = 2000;

}  // namespace rt::hotkeys
