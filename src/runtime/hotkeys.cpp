// Hotkeys (hotkeys.h): save / load state and the slot, on combinations of controller buttons
// or keys held together.
//
// A combination fires when its last button goes down while the others are held; when one
// combination contains another (Back + RB and RB), only the larger fires. Controllers are read
// straight from SDL (any gamepad, like the settings menu). A modifier - a button of a
// combination that plays no GameCube control, Back by default - mutes the game's buttons and
// triggers while it is held, and so does a combination that fired until it is let go: Back + RB
// must not also press what RB plays in the game.
#include "hotkeys.h"

#include <aurora/binding.hpp>
#include <aurora/input.hpp>
#include <aurora/pad.hpp>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_keyboard.h>

#include <algorithm>
#include <array>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "cam_keys.h"
#include "camera_api.h"
#include "ext.h"
#include "gyro.h"
#include "hw/gx_fifo.h"
#include "lang.h"
#include "mods.h"
#include "mod_ui.h"
#include "runtime.h"
#include "savestate.h"
#include "screenshot.h"
#include "settings.h"

namespace rt::hotkeys {
namespace {

using Set = std::vector<int>;  // pad: SDL_GamepadButton, or kAxis + a trigger axis; keys: SDL_Scancode
constexpr int kAxis = 100;
constexpr int kDevices = 2;    // 0 controller, 1 keyboard
constexpr size_t kMaxItems = 4;

bool automated() {
    static const bool a = envFlag("R2_BACKGROUND") || envFlag("R2_HEADLESS") || getenv("R2_INPUT");
    return a;
}

// Every hotkey: the built-in actions (settings::HotkeyAction), then the ones registered by name (ext::hotkeys)
constexpr int kMaxHotkeys = settings::HkCount + 32;
int hotkeyCount() { return settings::HkCount + ext::hotkeys.n; }
const ext::Hotkey* registered(int action) {
    const int i = action - settings::HkCount;
    return i >= 0 && i < ext::hotkeys.n ? &ext::hotkeys.fns[i] : nullptr;
}
// a registered hotkey that is switched off now: hidden, its keys the game's
bool usable(int action) {
    const ext::Hotkey* h = registered(action);
    return !h || !h->enabled || h->enabled();
}
std::string extraKey(const ext::Hotkey& h, bool pad) { return std::string("hotkey_") + h.name + (pad ? "_pad" : "_keys"); }
// the combination's text as settings.ini has it
std::string bindingOf(int action, bool pad) {
    if (const ext::Hotkey* h = registered(action)) return settings::extraValue(extraKey(*h, pad), pad ? h->pad : h->keys);
    settings::Settings& s = settings::get();
    return pad ? s.hotkeyPad[action] : s.hotkeyKeys[action];
}
void setBinding(int action, bool pad, const std::string& text) {
    if (const ext::Hotkey* h = registered(action)) settings::setExtra(extraKey(*h, pad), text);
    else (pad ? settings::get().hotkeyPad[action] : settings::get().hotkeyKeys[action]) = text;
}
const char* const kBuiltinNames[settings::HkCount] = {"save state", "load state", "next slot", "previous slot", "texture packs",
                                                      "audio commentary", "screenshot"};
const char* actionName(int action) {
    if (const ext::Hotkey* h = registered(action)) return h->label;
    return action >= 0 && action < settings::HkCount ? kBuiltinNames[action] : "?";
}

std::vector<std::string> split(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0;
    for (;;) {
        const size_t sep = s.find(" + ", start);
        std::string part = s.substr(start, sep == std::string::npos ? std::string::npos : sep - start);
        while (!part.empty() && part.back() == ' ') part.pop_back();
        while (!part.empty() && part.front() == ' ') part.erase(part.begin());
        if (!part.empty()) out.push_back(part);
        if (sep == std::string::npos) break;
        start = sep + 3;
    }
    return out;
}

Set parse(const std::string& s, bool pad) {
    Set out;
    for (const std::string& name : split(s)) {
        int item = -1;
        if (pad) {
            const SDL_GamepadButton b = SDL_GetGamepadButtonFromString(name.c_str());
            if (b != SDL_GAMEPAD_BUTTON_INVALID) item = int(b);
            else if (const SDL_GamepadAxis a = SDL_GetGamepadAxisFromString(name.c_str());
                     a == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || a == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER)
                item = kAxis + int(a);
        } else {
            const SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str());
            if (sc != SDL_SCANCODE_UNKNOWN) item = int(sc);
        }
        if (item < 0) return {};  // a name this SDL does not know: the whole combination is off
        if (std::find(out.begin(), out.end(), item) == out.end()) out.push_back(item);
    }
    return out;
}

std::string itemName(int item, bool pad) {
    if (!pad) return SDL_GetScancodeName(SDL_Scancode(item));
    const char* n = item >= kAxis ? SDL_GetGamepadStringForAxis(SDL_GamepadAxis(item - kAxis))
                                  : SDL_GetGamepadStringForButton(SDL_GamepadButton(item));
    return n ? n : "";
}

bool contains(const Set& held, const Set& combo) {
    for (int x : combo)
        if (std::find(held.begin(), held.end(), x) == held.end()) return false;
    return true;
}

Set heldPad() {
    static Set last;  // while the input thread updates the controllers (a device scan can take seconds)
    input::JoystickAccess joy;
    if (!joy) return last;
    Set s;
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    if (!ids) return last = s;
    for (int i = 0; i < n; i++) {
        SDL_Gamepad* g = SDL_GetGamepadFromID(ids[i]);
        if (!g) continue;
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT; b++)
            if (SDL_GetGamepadButton(g, SDL_GamepadButton(b))) s.push_back(b);
        for (SDL_GamepadAxis a : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER})
            if (SDL_GetGamepadAxis(g, a) > 16000) s.push_back(kAxis + int(a));
    }
    SDL_free(ids);
    std::sort(s.begin(), s.end());
    s.erase(std::unique(s.begin(), s.end()), s.end());
    return last = s;
}

Set heldKeys(bool all = false, bool scriptOnly = false) {
    Set s;
    int n = 0;
    const bool* k = SDL_GetKeyboardState(&n);
    // (the free camera has the keyboard: only F1-F12 and the keys of registered hotkeys that keep theirs stay hotkeys;
    // Page Up / Down and Home are its own. all: every key, for mod bindings made with editor = true)
    const bool camKeys = !all && cam::ownsKeyboard() && !gfx::menuOpen();  // (not while rebinding in the menu)
    Set kept;
    if (camKeys)
        for (int i = 0; i < ext::hotkeys.n; i++)
            if (ext::hotkeys.fns[i].keepWithCamKeys)
                for (const int sc : parse(bindingOf(settings::HkCount + i, false), false)) kept.push_back(sc);
    for (int i = 0; k && i < n; i++)
        if (((k[i] && !scriptOnly) || input::scriptKeyHeld(i)) && (!camKeys || (i >= SDL_SCANCODE_F1 && i <= SDL_SCANCODE_F12) || std::find(kept.begin(), kept.end(), i) != kept.end()))
            s.push_back(i);
    return s;
}

// parsed combinations, refreshed when the settings change
struct Parsed {
    std::string text;
    Set combo;
};
Parsed s_parsed[kMaxHotkeys][kDevices];
const Set& combo(int action, int device) {
    Parsed& p = s_parsed[action][device];
    const std::string t = bindingOf(action, device == 0);
    if (p.text != t || (p.combo.empty() && !t.empty())) {
        p.text = t;
        p.combo = parse(t, device == 0);
    }
    return p.combo;
}

bool s_was[kMaxHotkeys][kDevices] = {};
Set s_modifiers;        // controller buttons that only serve as hotkey modifiers
Set s_mutedUntilUp;     // a combination that fired: muted until all of it is up
bool s_mute = false;
const void* s_bindingsSeen = nullptr;
std::string s_modifierKey;  // the combinations the modifiers were computed for

// Modifiers: the buttons of multi-button combinations that play nothing in the game (port 1).
void refreshModifiers() {
    const auto set = aurora::pad::binding_set(0);
    std::string key;
    for (int a = 0; a < hotkeyCount(); a++)  // (a switched-off hotkey's buttons are no modifiers)
        key += combo(a, 0).size() > 1 && usable(a) ? bindingOf(a, true) + ";" : ";";
    if (set.get() == s_bindingsSeen && key == s_modifierKey) return;
    s_bindingsSeen = set.get();
    s_modifierKey = key;
    Set bound;
    if (set) {
        using aurora::binding::PhysicalInput;
        // GameCube controls only (Aurora also binds Back, Guide, ... to extended buttons the game
        // never sees)
        const auto& c = aurora::pad::controls();
        const aurora::binding::ControlId gc[] = {c.a,  c.b,    c.x,    c.y,     c.z,     c.start, c.l,      c.r,       c.up,
                                                 c.down, c.left, c.right, c.leftX, c.leftY, c.rightX, c.rightY, c.triggerL, c.triggerR};
        for (const auto& b : set->bindings) {
            if (std::find(std::begin(gc), std::end(gc), b.target) == std::end(gc)) continue;
            if (const auto* g = b.input.control.get_if<PhysicalInput::GamepadButton>()) bound.push_back(int(g->button));
            if (const auto* x = b.input.control.get_if<PhysicalInput::GamepadAxis>()) bound.push_back(kAxis + int(x->axis));
        }
    }
    s_modifiers.clear();
    for (int a = 0; a < hotkeyCount(); a++) {
        const Set& c = combo(a, 0);
        if (c.size() < 2 || !usable(a)) continue;
        for (int x : c)
            if (std::find(bound.begin(), bound.end(), x) == bound.end() &&
                std::find(s_modifiers.begin(), s_modifiers.end(), x) == s_modifiers.end())
                s_modifiers.push_back(x);
    }
    std::string names;
    for (int x : s_modifiers) names += " " + itemName(x, true);
    logf("hotkey", "modifiers (the game's buttons are muted while held):%s", names.empty() ? " none" : names.c_str());
}

void fire(int action) {
    if (const ext::Hotkey* h = registered(action)) {
        if (h->fire) h->fire();
        return;
    }
    settings::Settings& s = settings::get();
    switch (action) {
    case settings::HkSaveState: state::request(state::Op::Save, s.stateSlot); break;
    case settings::HkLoadState: state::request(state::Op::Load, s.stateSlot); break;
    case settings::HkNextSlot:
    case settings::HkPrevSlot: {
        s.stateSlot = action == settings::HkNextSlot ? s.stateSlot % state::kSlots + 1
                                                     : (s.stateSlot + state::kSlots - 2) % state::kSlots + 1;
        settings::save();
        const std::string info = state::slotInfo(s.stateSlot);
        gfx::toast(lang::text("HOTKEY_SLOT", {std::to_string(s.stateSlot), info.empty() ? lang::text("HOTKEY_SLOT_EMPTY") : info}));
        break;
    }
    case settings::HkToggleTextures: gfx::toast(mods::toggleTexturesShown()); break;
    case settings::HkCommentary: commentaryToggle(); break;  // (hle_game.cpp, at the game's next frame)
    case settings::HkScreenshot: screenshot::take(); break;  // (screenshot.cpp)
    default: break;
    }
}

struct Capture {
    bool active = false;
    int action = -1;
    bool pad = true;
    bool armed = false;  // everything was let go once (the button that started it)
    Set best, prev;
    u64 startTb = 0;
} s_cap;

// ---- mod inputs (hotkeys.h) ----------------------------------------------------------------------
struct ModInput {
    std::string name, mod, label;
    std::string defKeys, defPad;  // the mod's defaults
    std::string keys, pad;        // in use (the player's choice, else the default)
    bool loaded = false;          // a loaded mod bound it (this run)
};
std::mutex s_modMu;
std::vector<ModInput> s_modInputs;  // (s_modMu)
int s_modRevision = 0;              // (s_modMu) changes with any binding: tick parses again
bool s_modLoaded = false;

std::filesystem::path modInputsPath() {
    const std::string dir = mods::userDir();
    return std::filesystem::path(std::u8string(dir.begin(), dir.end())) / "mod_inputs.txt";
}
// one line per input, fields split by tabs: name, mod, label, default keys, default controller,
// keys, controller
void modInputsLoadLocked() {
    if (s_modLoaded) return;
    s_modLoaded = true;
    std::ifstream f(modInputsPath());
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        std::vector<std::string> parts;
        size_t start = 0;
        for (;;) {
            const size_t tab = line.find('\t', start);
            parts.push_back(line.substr(start, tab == std::string::npos ? std::string::npos : tab - start));
            if (tab == std::string::npos) break;
            start = tab + 1;
        }
        if (parts.size() < 7 || parts[0].empty()) continue;
        s_modInputs.push_back({parts[0], parts[1], parts[2], parts[3], parts[4], parts[5], parts[6], false});
    }
}
void modInputsSaveLocked() {
    std::error_code ec;
    std::filesystem::create_directories(modInputsPath().parent_path(), ec);
    std::ofstream f(modInputsPath(), std::ios::trunc);
    if (!f) {
        logf("hotkey", "mod inputs: could not write %s", modInputsPath().string().c_str());
        return;
    }
    f << "# Red Two: the keys and controller buttons of Lua mods' inputs (Controls > MOD INPUTS)\n"
         "# name, mod, label, default keys, default controller, keys, controller - split by tabs\n";
    for (const ModInput& m : s_modInputs)
        f << m.name << '\t' << m.mod << '\t' << m.label << '\t' << m.defKeys << '\t' << m.defPad << '\t' << m.keys << '\t' << m.pad << '\n';
}
// The bindings the mods made now (modui), merged in: new ones take their defaults; a default the mod
// changed replaces the old one unless the player picked their own.
void modInputsMerge(const std::vector<modui::Bind>& binds) {
    std::lock_guard lk(s_modMu);
    modInputsLoadLocked();
    bool changed = false;
    for (ModInput& m : s_modInputs) m.loaded = false;
    for (const modui::Bind& b : binds) {
        auto it = std::find_if(s_modInputs.begin(), s_modInputs.end(), [&](const ModInput& m) { return m.name == b.name; });
        if (it == s_modInputs.end()) {
            s_modInputs.push_back({b.name, b.mod, b.label, b.keys, b.pad, b.keys, b.pad, true});
            changed = true;
            continue;
        }
        it->loaded = true;
        if (it->keys == it->defKeys && it->keys != b.keys) it->keys = b.keys, changed = true;
        if (it->pad == it->defPad && it->pad != b.pad) it->pad = b.pad, changed = true;
        if (it->defKeys != b.keys || it->defPad != b.pad || it->mod != b.mod || it->label != b.label) {
            it->defKeys = b.keys, it->defPad = b.pad, it->mod = b.mod, it->label = b.label;
            changed = true;
        }
    }
    // An input a loaded mod no longer binds is gone from it (2026-12-20: the level editor's old RECORD key, removed
    // 2026-12-08, still showed beside REC FLIGHT): dropped, unless the player picked their own keys for it (a mod may
    // bind some inputs only later or only sometimes; a player's choice is kept for then)
    std::vector<std::string> bindingMods;
    for (const modui::Bind& b : binds)
        if (std::find(bindingMods.begin(), bindingMods.end(), b.mod) == bindingMods.end()) bindingMods.push_back(b.mod);
    const size_t before = s_modInputs.size();
    std::erase_if(s_modInputs, [&](const ModInput& m) {
        return !m.loaded && m.keys == m.defKeys && m.pad == m.defPad &&
               std::find(bindingMods.begin(), bindingMods.end(), m.mod) != bindingMods.end();
    });
    if (s_modInputs.size() != before) {
        logf("hotkey", "mod inputs: %zu no longer bound by their mod, dropped", before - s_modInputs.size());
        changed = true;
    }
    if (changed) modInputsSaveLocked();
    s_modRevision++;
}
// what a mod input uses now ("" none)
std::string modInputCombo(const std::string& name, bool pad) {
    std::lock_guard lk(s_modMu);
    for (const ModInput& m : s_modInputs)
        if (m.name == name) return pad ? m.pad : m.keys;
    return "";
}
void modInputSet(int i, bool pad, const std::string& text) {
    std::lock_guard lk(s_modMu);
    modInputsLoadLocked();
    if (i < 0 || size_t(i) >= s_modInputs.size()) return;
    (pad ? s_modInputs[size_t(i)].pad : s_modInputs[size_t(i)].keys) = text;
    modInputsSaveLocked();
    s_modRevision++;
}

// R2_HOTKEY_TEST=<seconds> (automated runs, with R2_BG_PADS=1): from then on a virtual gamepad
// holds Back + RB (save), Back + LB (load), Back + d-pad right (next slot), then taps Back alone
// twice (the menu opens and closes on its release); logs what the game's port 1 saw meanwhile.
void selfTest() {
    static const double start = getenv("R2_HOTKEY_TEST") ? atof(getenv("R2_HOTKEY_TEST")) : -1.0;
    if (start < 0) return;
    static const u64 t0 = tbNow();
    const double t = double(tbNow() - t0) / double(kTbClock) - start;
    if (t < 0) return;
    static SDL_Joystick* joy = nullptr;
    if (!joy) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = "Red Two hotkey test pad";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        joy = id ? SDL_OpenJoystick(id) : nullptr;
        logf("hotkey", "test: virtual gamepad %s", joy ? "attached" : SDL_GetError());
        if (!joy) return;
    }
    struct Step {
        double at;
        SDL_GamepadButton button;
        bool down;
        const char* what;
    };
    // R2_HOTKEY_TEST_BIND=1 (with R2_MENU=1 R2_MENU_SECTION=4 R2_MENU_PAD=1 R2_MENU_ROW=14): A on
    // the save state row, then Back + left trigger: the new combination
    static const bool bind = envFlag("R2_HOTKEY_TEST_BIND");
    if (bind) {
        static int stage = 0;
        auto at = [&](double when) { return t >= when && stage == int(when * 10); };
        if (stage == 0 && t >= 1.0) {
            SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_SOUTH, true);
            stage = 12;
        } else if (at(1.2)) {
            SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_SOUTH, false);
            stage = 25;
        } else if (at(2.5)) {
            logf("hotkey", "test: capturing %d (action %d)", int(capturing()), captureAction());
            SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_BACK, true);
            stage = 28;
        } else if (at(2.8)) {
            SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 32767);
            stage = 32;
        } else if (at(3.2)) {
            SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFT_TRIGGER, 0);
            stage = 34;
        } else if (at(3.4)) {
            SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_BACK, false);
            stage = 40;
        } else if (at(4.0)) {
            logf("hotkey", "test: capturing %d, save state is now '%s' (%s), menu open %d", int(capturing()),
                 settings::get().hotkeyPad[settings::HkSaveState].c_str(), label(settings::HkSaveState, true).c_str(),
                 int(gfx::menuOpen()));
            stage = 99;
        }
        return;
    }
    static const Step steps[] = {
        {2.0, SDL_GAMEPAD_BUTTON_BACK, true, "back down"},           {2.3, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, true, "rb down"},
        {2.6, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, false, "rb up"},    {2.8, SDL_GAMEPAD_BUTTON_BACK, false, "back up"},
        {7.0, SDL_GAMEPAD_BUTTON_BACK, true, "back down"},           {7.3, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, true, "lb down"},
        {7.6, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, false, "lb up"},     {7.8, SDL_GAMEPAD_BUTTON_BACK, false, "back up"},
        {10.0, SDL_GAMEPAD_BUTTON_BACK, true, "back down"},          {10.3, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, true, "right down"},
        {10.6, SDL_GAMEPAD_BUTTON_DPAD_RIGHT, false, "right up"},    {10.8, SDL_GAMEPAD_BUTTON_BACK, false, "back up"},
        {13.0, SDL_GAMEPAD_BUTTON_BACK, true, "back alone down"},    {13.2, SDL_GAMEPAD_BUTTON_BACK, false, "back alone up"},
        {16.0, SDL_GAMEPAD_BUTTON_BACK, true, "back alone down"},    {16.2, SDL_GAMEPAD_BUTTON_BACK, false, "back alone up"},
    };
    static size_t next = 0;
    while (next < std::size(steps) && t >= steps[next].at) {
        const Step& s = steps[next++];
        SDL_SetJoystickVirtualButton(joy, s.button, s.down);
        logf("hotkey", "test: %s (menu %d, game muted %d, port 1 buttons %04X)", s.what, int(gfx::menuOpen()), int(s_mute),
             padState(0).buttons);
    }
}

}  // namespace

void tick() {
    static const bool test = envFlag("R2_HOTKEY_TEST");
    // R2_TEXTURE_TOGGLE_TEST=<seconds>: the texture pack hotkey's action once, then (automated
    // runs take no hotkeys)
    if (static const char* tt = getenv("R2_TEXTURE_TOGGLE_TEST"); tt) {
        static const u64 t0 = tbNow();
        static bool done = false;
        if (!done && double(tbNow() - t0) / double(kTbClock) >= atof(tt)) {
            done = true;
            logf("hotkey", "texture toggle test");
            fire(settings::HkToggleTextures);
        }
    }
    // R2_COMMENTARY_TEST=<seconds>[,<seconds>...]: the commentary hotkey's action at those times
    if (static const char* ct = getenv("R2_COMMENTARY_TEST"); ct) {
        static const u64 t0 = tbNow();
        static const char* next = ct;
        if (next && *next && double(tbNow() - t0) / double(kTbClock) >= atof(next)) {
            logf("hotkey", "commentary test");
            fire(settings::HkCommentary);
            const char* comma = strchr(next, ',');
            next = comma ? comma + 1 : nullptr;
        }
    }
    selfTest();
    refreshModifiers();
    // (not while a mod window's text field takes typing: ui.window field, modui::typing)
    // (an automated run: only R2_INPUT's own KEY_ presses, so the real keyboard and pads can't reach a background game)
    const bool open = !gfx::menuOpen() && !s_cap.active && !modui::typing(), real = !automated() || test;
    const bool enabled = open && real;
    const Set held[kDevices] = {enabled ? heldPad() : Set{}, open ? heldKeys(false, !real) : Set{}};
    const int count = hotkeyCount();
    bool sat[kMaxHotkeys][kDevices] = {};
    for (int d = 0; d < kDevices; d++)
        for (int a = 0; a < count; a++)  // (a registered hotkey switched off: its keys stay the game's)
            sat[a][d] = !combo(a, d).empty() && usable(a) && contains(held[d], combo(a, d));
    // Lua mods' bindings (input.bind, lua_play.cpp): checked like the hotkeys; a larger combination
    // covers a smaller one either way (Back + d-pad down does not also move the debug list)
    static int modGen = -1;
    static std::vector<modui::Bind> modBinds;
    static std::vector<std::array<Set, kDevices>> modCombos;
    static std::vector<std::array<bool, kDevices>> modWas;
    static int modRev = -1;
    if (const int g = modui::bindGeneration(); g != modGen) {
        modGen = g;
        modBinds = modui::binds();
        modInputsMerge(modBinds);
        modRev = -1;
    }
    if (int rev; (rev = [] { std::lock_guard lk(s_modMu); return s_modRevision; }()) != modRev) {
        // (the player's choices, Controls > MOD INPUTS)
        modRev = rev;
        modCombos.clear();
        for (const modui::Bind& b : modBinds) {
            const std::string pad = modInputCombo(b.name, true), keys = modInputCombo(b.name, false);
            modCombos.push_back({parse(pad, true), parse(keys, false)});
            if (!pad.empty() && modCombos.back()[0].empty()) logf("hotkey", "mod input %s: controller '%s' not understood", b.name.c_str(), pad.c_str());
            if (!keys.empty() && modCombos.back()[1].empty()) logf("hotkey", "mod input %s: keys '%s' not understood", b.name.c_str(), keys.c_str());
        }
        modWas.assign(modBinds.size(), {false, false});
    }
    std::vector<std::array<bool, kDevices>> modSat(modBinds.size(), {false, false});
    const bool anyEditor = std::any_of(modBinds.begin(), modBinds.end(), [](const modui::Bind& b) { return b.editor; });
    const Set keysAll = open && anyEditor ? heldKeys(true, !real) : Set{};  // (input.bind editor = true: the free camera's keys too)
    for (size_t m = 0; m < modBinds.size(); m++)
        for (int d = 0; d < kDevices; d++) {
            const Set& h = d == 1 && modBinds[m].editor ? keysAll : held[d];
            modSat[m][d] = !modCombos[m][d].empty() && contains(h, modCombos[m][d]);
        }
    for (int d = 0; d < kDevices; d++)
        for (int a = 0; a < count; a++) {
            if (!sat[a][d] || s_was[a][d]) continue;
            bool covered = false;  // a larger combination holding this one is down too: that one counts
            for (int o = 0; o < count && !covered; o++)
                covered = o != a && sat[o][d] && combo(o, d).size() > combo(a, d).size() && contains(combo(o, d), combo(a, d));
            for (size_t m = 0; m < modBinds.size() && !covered; m++)
                covered = modSat[m][d] && modCombos[m][d].size() > combo(a, d).size() && contains(modCombos[m][d], combo(a, d));
            if (covered) continue;
            // the commentary's L3 is also the gyro button of a controller without stick touch or a
            // touchpad (a Switch Pro Controller): with gyro aiming on, the gyro keeps it
            if (a == settings::HkCommentary && d == 0 && settings::get().gyroMode != settings::GyroMode::Off) {
                const int g = gyro::effectiveButton();
                if (g >= 0 && combo(a, d).size() == 1 && combo(a, d)[0] == SDL_GetGamepadButtonFromString(gyro::kButtons[g].sdlName))
                    continue;
            }
            logf("hotkey", "%s: %s", label(a, d == 0).c_str(), actionName(a));
            fire(a);
            if (d == 0) s_mutedUntilUp = combo(a, d);
        }
    for (size_t m = 0; m < modBinds.size(); m++)
        for (int d = 0; d < kDevices; d++) {
            if (!modSat[m][d] || modWas[m][d]) continue;
            bool covered = false;
            for (int o = 0; o < count && !covered; o++)
                covered = sat[o][d] && combo(o, d).size() > modCombos[m][d].size() && contains(combo(o, d), modCombos[m][d]);
            if (covered) continue;
            logf("hotkey", "mod input %s (%s)", modBinds[m].name.c_str(), d == 0 ? "controller" : "keyboard");
            modui::fireBind(modBinds[m].name);
            if (d == 0) s_mutedUntilUp = modCombos[m][d];
        }
    modWas = modSat;
    {  // (input.held: the mod bindings held down now, keyboard or controller)
        std::vector<std::string> heldNow;
        for (size_t m = 0; m < modBinds.size(); m++)
            if (modSat[m][0] || modSat[m][1]) heldNow.push_back(modBinds[m].name);
        modui::setBindsHeld(std::move(heldNow));
    }
    for (int d = 0; d < kDevices; d++)
        for (int a = 0; a < count; a++) s_was[a][d] = sat[a][d];
    // the game's buttons: muted while a modifier is down, or a fired combination is not all up
    bool any = false;
    for (int x : s_mutedUntilUp) any |= std::find(held[0].begin(), held[0].end(), x) != held[0].end();
    if (!any) s_mutedUntilUp.clear();
    bool mod = false;
    for (int x : s_modifiers) mod |= std::find(held[0].begin(), held[0].end(), x) != held[0].end();
    s_mute = mod || !s_mutedUntilUp.empty();
}

bool muteGame() { return s_mute; }

std::string labelOf(const Set& c, bool pad);
std::string label(int action, bool pad) {
    if (action >= kCamKeyAction) return camkeys::label(action - kCamKeyAction);
    if (action >= kModAction) {
        std::string text;
        {
            std::lock_guard lk(s_modMu);
            modInputsLoadLocked();
            const size_t i = size_t(action - kModAction);
            if (i < s_modInputs.size()) text = pad ? s_modInputs[i].pad : s_modInputs[i].keys;
        }
        return labelOf(parse(text, pad), pad);
    }
    return labelOf(combo(action, pad ? 0 : 1), pad);
}
std::string labelOf(const Set& c, bool pad) {
    if (c.empty()) return "-";
    SDL_Gamepad* g = nullptr;
    if (pad)
        if (const auto src = aurora::pad::port_controller(0)) g = SDL_GetGamepadFromID(aurora::input::gamepad_for_source(src));
    std::string out;
    using aurora::binding::PhysicalInput;
    for (int x : c) {
        if (!out.empty()) out += " + ";
        PhysicalInput in;
        if (!pad) in.control = PhysicalInput::Key{SDL_Scancode(x)};
        else if (x >= kAxis) in.control = PhysicalInput::GamepadAxis{SDL_GamepadAxis(x - kAxis), PhysicalInput::GamepadAxis::Direction::Positive};
        else in.control = PhysicalInput::GamepadButton{SDL_GamepadButton(x)};
        out += aurora::binding::input_label(in, g);
    }
    return out;
}

void captureStart(int action, bool pad) {
    s_cap = Capture{};
    s_cap.active = true;
    s_cap.action = action;
    s_cap.pad = pad && action < kCamKeyAction;  // (the camera's keys are keyboard only)
    s_cap.startTb = tbNow();
}

bool capturing() { return s_cap.active; }
int captureAction() { return s_cap.active ? s_cap.action : -1; }
void captureCancel() { s_cap = Capture{}; }

void captureTick() {
    if (!s_cap.active) return;
    Set held = s_cap.pad ? heldPad() : heldKeys();
    if (!s_cap.pad) {
        if (std::find(held.begin(), held.end(), int(SDL_SCANCODE_ESCAPE)) != held.end()) return captureCancel();
        std::erase(held, int(SDL_SCANCODE_F1));  // (the menu's own key)
    }
    if (tbNow() - s_cap.startTb > 10 * kTbClock) return captureCancel();
    if (!s_cap.armed) {
        if (held.empty()) s_cap.armed = true;
        return;
    }
    bool released = false;
    for (int x : s_cap.prev) released |= std::find(held.begin(), held.end(), x) == held.end();
    if (released && !s_cap.best.empty()) {
        std::string text;
        for (int x : s_cap.best) text += (text.empty() ? "" : " + ") + itemName(x, s_cap.pad);
        if (s_cap.action >= kCamKeyAction) {
            camkeys::set(s_cap.action - kCamKeyAction, text);
        } else if (s_cap.action >= kModAction) {
            modInputSet(s_cap.action - kModAction, s_cap.pad, text);
        } else {
            setBinding(s_cap.action, s_cap.pad, text);
            settings::save();
        }
        logf("hotkey", "%s bound to %s", s_cap.pad ? "controller" : "keyboard", text.c_str());
        s_cap = Capture{};
        return;
    }
    for (int x : held)  // in the order they went down
        if (s_cap.best.size() < kMaxItems && std::find(s_cap.best.begin(), s_cap.best.end(), x) == s_cap.best.end())
            s_cap.best.push_back(x);
    s_cap.prev = held;
}

void clear(int action, bool pad) {
    if (action >= kCamKeyAction) return camkeys::clear(action - kCamKeyAction);
    if (action >= kModAction) return modInputSet(action - kModAction, pad, "");
    setBinding(action, pad, "");
    settings::save();
}

void resetDefaults(bool pad) {
    for (int a = 0; a < settings::HkCount; a++) setBinding(a, pad, settings::hotkeyDefault(a, pad));
    for (int i = 0; i < ext::hotkeys.n; i++) setBinding(settings::HkCount + i, pad, pad ? ext::hotkeys.fns[i].pad : ext::hotkeys.fns[i].keys);
    settings::save();
    std::lock_guard lk(s_modMu);
    modInputsLoadLocked();
    for (ModInput& m : s_modInputs) (pad ? m.pad : m.keys) = pad ? m.defPad : m.defKeys;
    modInputsSaveLocked();
    s_modRevision++;
}

void muteHeldPad() {
    Set held = heldPad();
    if (held.empty()) return;
    for (int x : held)
        if (std::find(s_mutedUntilUp.begin(), s_mutedUntilUp.end(), x) == s_mutedUntilUp.end()) s_mutedUntilUp.push_back(x);
    s_mute = true;
    logf("hotkey", "%zu held controller button(s) kept from the game until let go", held.size());
}
bool modInputsKnown() { return modui::modsStarted(); }
int count() { return hotkeyCount(); }
const char* name(int action) {
    if (const ext::Hotkey* h = registered(action)) return h->label;
    static const char* const kKeys[settings::HkCount] = {"HOTKEY_SAVE_STATE", "HOTKEY_LOAD_STATE", "HOTKEY_NEXT_SLOT",
                                                         "HOTKEY_PREV_SLOT", "HOTKEY_TEXTURE_PACKS", "HOTKEY_COMMENTARY",
                                                         "HOTKEY_SCREENSHOT"};
    if (action < 0 || action >= settings::HkCount) return "";
    thread_local std::string text[settings::HkCount];  // (the pointer lives until the next call for this action)
    text[action] = lang::text(kKeys[action]);
    return text[action].c_str();
}
bool shown(int action) { return usable(action); }
std::string keysOf(const char* hotkeyName) {
    for (int i = 0; i < ext::hotkeys.n; i++)
        if (!strcmp(ext::hotkeys.fns[i].name, hotkeyName)) return bindingOf(settings::HkCount + i, false);
    return "";
}
int modInputCount() {
    std::lock_guard lk(s_modMu);
    modInputsLoadLocked();
    return int(s_modInputs.size());
}
std::string modInputLabel(int i) {
    std::lock_guard lk(s_modMu);
    if (i < 0 || size_t(i) >= s_modInputs.size()) return "";
    const ModInput& m = s_modInputs[size_t(i)];
    return m.label.empty() ? m.name : m.label;
}
std::string modInputMod(int i) {
    std::lock_guard lk(s_modMu);
    return i >= 0 && size_t(i) < s_modInputs.size() ? s_modInputs[size_t(i)].mod : "";
}
bool modInputLoaded(int i) {
    std::lock_guard lk(s_modMu);
    return i >= 0 && size_t(i) < s_modInputs.size() && s_modInputs[size_t(i)].loaded;
}
bool modInputKeys(const std::string& name, std::string& keys, std::string& pad) {
    std::lock_guard lk(s_modMu);
    modInputsLoadLocked();
    for (const ModInput& m : s_modInputs)
        if (m.name == name) {
            keys = m.keys, pad = m.pad;
            return true;
        }
    return false;
}

}  // namespace rt::hotkeys
