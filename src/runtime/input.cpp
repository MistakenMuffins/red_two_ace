// Controllers: Aurora reads gamepads (SDL3, GameCube adapters) and the keyboard; the result
// feeds the SI model (hw/hw.cpp), which answers the game's own controller polling.
#ifdef _WIN32
#include <windows.h>
#endif

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_joystick.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_timer.h>
#include <aurora/aurora.h>
#include <aurora/input.hpp>
#include <aurora/pad.hpp>
#include <dolphin/pad.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "coop_menu.h"
#include "gyro.h"
#include "mouse_flight.h"
#include "wingman_hud.h"
#include "control.h"
#include "locking_rocket.h"
#include "cutscene.h"
#include "camera_api.h"
#include "free_cam.h"
#include "hangar_bay.h"
#include "hw/gx_fifo.h"
#include "hotkeys.h"
#include "lang.h"
#include "menu_keys.h"
#include "mod_ui.h"
#include "ext.h"
#include "nav.h"
#include "game_addrs.h"
#include "hud_panels.h"
#include "player_ion.h"
#include "runtime.h"
#include "settings.h"

namespace rt::input {

// The half presses (issue #83, Tatooine Training: "You can slow your craft by gently squeezing the
// left shoulder button" - a key pressed the whole trigger, brake and click, and the lesson never
// counted it). A half press is a binding of a trigger's analog axis alone below the full scale;
// curveTrigger (controllers, and port 1 with only the keyboard) spreads the analog value over the
// game's range, so this scale gives the game triggerHalf percent of it whatever the device.
// A trigger's analog travel as curveTrigger spreads it: up to kTrigRest reads 0, the click's
// threshold (Aurora's, 95% of the travel) the game's full range
constexpr float kTrigRest = 0.04f, kTrigClick = 31151.f / 32767.f;
float halfPressScale() { return kTrigRest + (kTrigClick - kTrigRest) * float(settings::get().triggerHalf) / 100.f; }
bool isHalfPress(float bindingScale) { return bindingScale > 0.f && bindingScale < 0.999f; }

namespace {
bool s_ready = false;

// R2_INPUT="<vblank>:<BUTTON>[*frames],...": scripted presses for automated runs.
struct Press {
    u64 start, frames;
    u32 button;  // GameCube buttons; kStick* / kTrig* above them
    u8 value = 0;  // kTrig*: the analog trigger value
};
// script names SUP / SDOWN / SLEFT / SRIGHT: the main stick pushed fully that way; LT<n> / RT<n>:
// the left / right trigger's analog value n (0-255) without the digital L / R press
constexpr u32 kStickUp = 1u << 16, kStickDown = 1u << 17, kStickLeft = 1u << 18, kStickRight = 1u << 19;
constexpr u32 kTrigL = 1u << 20, kTrigR = 1u << 21;
std::vector<Press> s_script;
// KEY_<SDL key name> (e.g. KEY_3): that key pressed as SDL key events - the keyboard's bindings
// then decide what the game gets (button = the scancode, value = down now). MOUSE_LEFT / MOUSE_RIGHT /
// MOUSE_MIDDLE: that mouse button as SDL events at the window's middle (button = kScriptMouse | SDL's number)
constexpr u32 kScriptMouse = 1u << 31;
std::vector<Press> s_keyScript;
// R2_INPUT_UNTIL=<screen> ("main", "mission_select", a level id: nav.h currentScreen): the script stops once that
// screen is up, so presses timed for a slow start don't carry on past it
std::string s_until;
u64 s_vblank = 0;

void parseScript(const char* s) {
    static const struct {
        const char* name;
        u32 bit;
    } names[] = {{"LEFT", 0x0001},      {"RIGHT", 0x0002},     {"DOWN", 0x0004},      {"UP", 0x0008},
                 {"Z", 0x0010},         {"R", 0x0020},         {"L", 0x0040},         {"A", 0x0100},
                 {"B", 0x0200},         {"X", 0x0400},         {"Y", 0x0800},         {"START", 0x1000},
                 {"SUP", kStickUp},     {"SDOWN", kStickDown}, {"SLEFT", kStickLeft}, {"SRIGHT", kStickRight}};
    while (*s) {
        char* end;
        const u64 start = strtoull(s, &end, 10);
        if (*end != ':') break;
        s = end + 1;
        std::string name;
        while (*s && *s != '*' && *s != ',') name += *s++;
        u64 frames = 6;
        if (*s == '*') frames = strtoull(s + 1, const_cast<char**>(&s), 10);
        for (auto& n : names)
            if (name == n.name) s_script.push_back({start, frames, n.bit});
        if (name.size() > 2 && (name[0] == 'L' || name[0] == 'R') && name[1] == 'T' && isdigit(u8(name[2])))
            s_script.push_back({start, frames, name[0] == 'L' ? kTrigL : kTrigR, u8(std::min(255, atoi(name.c_str() + 2)))});
        if (name == "MOUSE_LEFT" || name == "MOUSE_RIGHT" || name == "MOUSE_MIDDLE")
            s_keyScript.push_back({start, frames, kScriptMouse | (name == "MOUSE_LEFT" ? SDL_BUTTON_LEFT
                                                                  : name == "MOUSE_RIGHT" ? SDL_BUTTON_RIGHT : SDL_BUTTON_MIDDLE)});
        if (name.size() > 4 && !name.compare(0, 4, "KEY_")) {
            if (const SDL_Scancode sc = SDL_GetScancodeFromName(name.c_str() + 4); sc != SDL_SCANCODE_UNKNOWN)
                s_keyScript.push_back({start, frames, u32(sc)});
            else
                logf("input", "script: no key named '%s'", name.c_str() + 4);
        }
        while (*s == ',') s++;
    }
    logf("input", "%zu scripted presses", s_script.size());
}

// a profile's half presses to the setting's scale
void rescaleHalfPresses(aurora::pad::ProfileTarget target) {
    const auto& c = aurora::pad::controls();
    const float scale = halfPressScale();
    for (const auto control : {c.triggerL, c.triggerR}) {
        auto list = aurora::pad::bindings_for_control(target, control);
        bool changed = false;
        for (auto& b : list)
            if (isHalfPress(b.scale) && std::abs(b.scale - scale) > 1e-4f) {
                b.scale = scale;
                changed = true;
            }
        if (changed) aurora::pad::set_binding(target, control, std::move(list));
    }
}

void defaultKeyboard() {
    using aurora::binding::Binding;
    using aurora::binding::PhysicalInput;
    const auto& c = aurora::pad::controls();
    std::vector<Binding> keys;
    auto key = [&](aurora::binding::ControlId target, SDL_Scancode k, float scale = 1.f) {
        keys.push_back({.input = {.control = PhysicalInput::Key{k}}, .target = target, .scale = scale});
    };
    // Flight: WASD or the arrow keys; C-stick: IJKL.
    key(c.leftX, SDL_SCANCODE_A, -1.f);
    key(c.leftX, SDL_SCANCODE_D, 1.f);
    key(c.leftY, SDL_SCANCODE_W, 1.f);
    key(c.leftY, SDL_SCANCODE_S, -1.f);
    key(c.leftX, SDL_SCANCODE_LEFT, -1.f);
    key(c.leftX, SDL_SCANCODE_RIGHT, 1.f);
    key(c.leftY, SDL_SCANCODE_UP, 1.f);
    key(c.leftY, SDL_SCANCODE_DOWN, -1.f);
    key(c.rightX, SDL_SCANCODE_J, -1.f);
    key(c.rightX, SDL_SCANCODE_L, 1.f);
    key(c.rightY, SDL_SCANCODE_I, 1.f);
    key(c.rightY, SDL_SCANCODE_K, -1.f);
    key(c.a, SDL_SCANCODE_SPACE);
    key(c.b, SDL_SCANCODE_LSHIFT);
    key(c.x, SDL_SCANCODE_E);
    key(c.y, SDL_SCANCODE_Q);
    key(c.z, SDL_SCANCODE_R);
    key(c.l, SDL_SCANCODE_1);
    key(c.triggerL, SDL_SCANCODE_1);
    key(c.r, SDL_SCANCODE_2);
    key(c.triggerR, SDL_SCANCODE_2);
    key(c.triggerL, SDL_SCANCODE_3, halfPressScale());  // half presses (issue #83)
    key(c.triggerR, SDL_SCANCODE_4, halfPressScale());
    key(c.start, SDL_SCANCODE_RETURN);
    // the mouse's buttons like the controller's A and B (fire / accept / skip, secondary / back);
    // mouse_flight.cpp keeps them from the game's own menus, which take clicks themselves
    auto mouse = [&](aurora::binding::ControlId target, u8 button) {
        keys.push_back({.input = {.control = PhysicalInput::MouseButton{button}}, .target = target});
    };
    mouse(c.a, SDL_BUTTON_LEFT);
    mouse(c.b, SDL_BUTTON_RIGHT);
    key(c.up, SDL_SCANCODE_T);
    key(c.down, SDL_SCANCODE_G);
    key(c.left, SDL_SCANCODE_F);
    key(c.right, SDL_SCANCODE_H);
    aurora::pad::set_default_keyboard_bindings(0, std::move(keys));
}

// --- controller updates off the game thread ---------------------------------------------------
// SDL rescans its controllers inside SDL_UpdateJoysticks when Windows reports a device change:
// DirectInput, SDL's HIDAPI driver and its raw input driver each open every HID device and ask
// it for its names (on the user's machine 52 interfaces, ~0.5 s a pass: a Steam Controller
// puck's 13 at 18 ms each, wireless receivers, RGB controllers), holding SDL's joystick lock.
// SDL's event pump ran that on the game's thread: frames of 3-4 s at random moments, mid-cutscene
// too (Battle of Hoth; the profile showed hid.dll under dinput8.dll and SDL3.dll). The input
// thread now updates the controllers (SDL_HINT_AUTO_UPDATE_JOYSTICKS is off, gx_bridge.cpp)
// under s_joyMutex, and the game thread's own SDL controller calls (pads, rumble, hotkeys, menu)
// only try that mutex (JoystickAccess): while a scan runs they keep the previous state. Aurora's
// controller state itself comes from SDL events, which the window's event pump still delivers.
std::mutex s_joyMutex;

// Flight sticks and other joysticks SDL knows no gamepad layout for (issues #48 / #80: a
// Microsoft SideWinder showed as "no controller"): Aurora only reads gamepads, so each such
// joystick with at least two axes gets a generic layout, and SDL then reports it as a gamepad. A
// gamepad has four two-way axes, two one-way ones (the triggers) and 26 buttons, so that:
//  - axes 1-2 are the left stick, 3-4 the right stick, and axis 6 (5 on a stick with five) the two
//    triggers, one for each half: at rest in the middle neither is pulled (as one whole trigger a
//    stick's twist held the throttle half open, issue #109);
//  - the other axes' halves are buttons, as is every button: the first ten as A, B, X, Y, the bumpers,
//    Back, Start and the stick clicks, the rest as the names games have no use for; the first hat
//    is the D-pad.
// The right stick's axes are levers or pedals more often than not, and one resting at its end held
// the C-stick over: nothing is bound to them until the player does (plainDefaults). The Controls
// page binds any axis half, button or hat direction to any control and calls them by number
// (inputLabel). Called on the input thread with s_joyMutex held, about once a second.
struct PlainStick {
    SDL_JoystickID id = 0;
    bool hat = false;
    std::map<int, std::string> buttons;                    // SDL_GamepadButton -> "Button 11", "Axis 7 +", "Hat up" (ids: plainShown)
    std::map<int, std::pair<std::string, std::string>> axes;  // SDL_GamepadAxis -> its + and - half
    std::set<int> halves;                                  // the buttons that are axis halves
};
std::mutex s_plainMutex;
std::vector<PlainStick> s_plain;

void mapPlainJoysticks() {
    static std::vector<SDL_JoystickID> s_seen;
    int n = 0;
    SDL_JoystickID* ids = SDL_GetJoysticks(&n);
    if (!ids) return;
    for (int i = 0; i < n; i++) {
        const SDL_JoystickID id = ids[i];
        if (std::find(s_seen.begin(), s_seen.end(), id) != s_seen.end()) continue;
        s_seen.push_back(id);
        if (SDL_IsGamepad(id)) continue;
        SDL_Joystick* joy = SDL_OpenJoystick(id);
        if (!joy) continue;
        const int axes = SDL_GetNumJoystickAxes(joy), buttons = SDL_GetNumJoystickButtons(joy), hats = SDL_GetNumJoystickHats(joy);
        std::string name = SDL_GetJoystickName(joy) ? SDL_GetJoystickName(joy) : "Joystick";
        SDL_CloseJoystick(joy);
        if (axes < 2) continue;  // not a stick (keyboard-like HID devices, lighting controllers)
        std::erase(name, ',');
        char guid[64];
        SDL_GUIDToString(SDL_GetJoystickGUIDForID(id), guid, sizeof guid);
        static const char* kAxes[] = {"leftx", "lefty", "rightx", "righty"};
        static const char* kButtons[] = {"a", "b", "x", "y", "leftshoulder", "rightshoulder", "back", "start", "leftstick",
                                         "rightstick", "misc1", "paddle1", "paddle2", "paddle3", "paddle4", "touchpad",
                                         "misc2", "misc3", "misc4", "misc5", "misc6", "guide"};
        constexpr int kMaxButtons = int(std::size(kButtons));
        PlainStick plain;
        plain.id = id;
        plain.hat = hats > 0;
        std::string map = std::string(guid) + "," + name;
        const auto add = [&map](const std::string& to, const std::string& from) { map += "," + to + ":" + from; };
        const auto axisName = [](int a, const char* half) { return "Axis " + std::to_string(a + 1) + half; };
        for (int a = 0; a < axes && a < int(std::size(kAxes)); a++) {
            add(kAxes[a], "a" + std::to_string(a));
            plain.axes[SDL_GetGamepadAxisFromString(kAxes[a])] = {axisName(a, " +"), axisName(a, " -")};
        }
        const int split = axes >= 6 ? 5 : axes == 5 ? 4 : -1;  // the axis on the two triggers
        if (split >= 0) {
            add("righttrigger", "+a" + std::to_string(split));
            add("lefttrigger", "-a" + std::to_string(split));
            plain.axes[SDL_GAMEPAD_AXIS_RIGHT_TRIGGER] = {axisName(split, " +"), ""};
            plain.axes[SDL_GAMEPAD_AXIS_LEFT_TRIGGER] = {axisName(split, " -"), ""};
        }
        for (int b = 0; b < buttons && b < kMaxButtons; b++) {
            add(kButtons[b], "b" + std::to_string(b));
            plain.buttons[SDL_GetGamepadButtonFromString(kButtons[b])] = "Button " + std::to_string(b + 1);
        }
        int free = kMaxButtons - 1;  // the other axes' halves, from the list's end
        for (int a = int(std::size(kAxes)); a < axes; a++) {
            if (a == split || free - 1 < buttons) continue;
            for (const char* half : {"+", "-"}) {
                const int button = SDL_GetGamepadButtonFromString(kButtons[free]);
                add(kButtons[free--], half + ("a" + std::to_string(a)));
                plain.buttons[button] = axisName(a, (std::string(" ") + half).c_str());
                plain.halves.insert(button);
            }
        }
        if (hats > 0) {
            map += ",dpup:h0.1,dpright:h0.2,dpdown:h0.4,dpleft:h0.8";
            plain.buttons[SDL_GAMEPAD_BUTTON_DPAD_UP] = "Hat up";
            plain.buttons[SDL_GAMEPAD_BUTTON_DPAD_RIGHT] = "Hat right";
            plain.buttons[SDL_GAMEPAD_BUTTON_DPAD_DOWN] = "Hat down";
            plain.buttons[SDL_GAMEPAD_BUTTON_DPAD_LEFT] = "Hat left";
        }
        {
            std::lock_guard lk(s_plainMutex);
            s_plain.push_back(std::move(plain));
        }
        const int rc = SDL_AddGamepadMapping(map.c_str());
        logf("input", "joystick '%s' (%d axes, %d buttons, %d hats) has no gamepad layout: %s", name.c_str(), axes, buttons, hats,
             rc >= 0 ? "given a generic one (axes 1-2 the control stick; Controls binds every axis, button and hat)" : SDL_GetError());
        logf("input", "joystick layout: %s", map.c_str());
    }
    SDL_free(ids);
}

void joystickThread() {
#ifdef _WIN32
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!timer) timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    LARGE_INTEGER due{};
    due.QuadPart = -20000;  // 2 ms (100 ns units), then every 2 ms: 500 Hz
    SetWaitableTimer(timer, &due, 2, nullptr, nullptr, FALSE);
#else
    auto next = std::chrono::steady_clock::now();
#endif
    u64 lastLog = 0;
    for (;;) {
#ifdef _WIN32
        WaitForSingleObject(timer, INFINITE);
#else
        next += std::chrono::milliseconds(2);  // 500 Hz
        std::this_thread::sleep_until(next);
#endif
        // A controller came or went: Aurora opens or closes it on the game thread (SDL calls that
        // wait for the joystick lock), so no new scan starts before it has.
        if (SDL_PeepEvents(nullptr, 0, SDL_PEEKEVENT, SDL_EVENT_GAMEPAD_ADDED, SDL_EVENT_GAMEPAD_REMAPPED) > 0) continue;
        const u64 t0 = tbNow();
        {
            std::lock_guard lock(s_joyMutex);
            SDL_UpdateJoysticks();
            static u64 lastMap = 0;
            if (t0 - lastMap > kTbClock) {
                lastMap = t0;
                mapPlainJoysticks();
            }
        }
        const u64 t1 = tbNow();
        if (t1 - t0 > kTbClock / 10 && t1 - lastLog > kTbClock) {
            lastLog = t1;
            logf("input", "controller scan: %.0f ms on the input thread (the game kept running)",
                 double(t1 - t0) * 1000.0 / double(kTbClock));
        }
    }
}

// R2_JOY_SCAN_TEST=<seconds>: from then on, every 5 s the input thread holds SDL's joystick lock
// for 3 s, as a slow device scan does (the game thread must keep its frame rate)
void scanTest() {
    const char* e = getenv("R2_JOY_SCAN_TEST");
    if (!e) return;
    const double start = atof(e);
    std::thread([start] {
        std::this_thread::sleep_for(std::chrono::duration<double>(start));
        for (int i = 0; i < 6; i++) {
            {
                std::lock_guard lock(s_joyMutex);
                SDL_LockJoysticks();
                logf("input", "scan test: joystick lock held for 3 s");
                std::this_thread::sleep_for(std::chrono::seconds(3));
                SDL_UnlockJoysticks();
            }
            std::this_thread::sleep_for(std::chrono::seconds(2));
        }
    }).detach();
}

PADStatus s_lastPads[PAD_CHANMAX] = {};  // what PADRead gave last (reused while a scan runs)
u32 s_rumbleWant[PAD_CHANMAX] = {}, s_rumbleSent[PAD_CHANMAX] = {};

// Rumble follows the input in use: the keyboard or mouse used last (a key or mouse button
// pressed, the mouse moved a few pixels, the wheel) turns the controller's motor off until a
// controller button is pressed or a stick / trigger pushed past half again. A pad left on the
// desk while playing with the mouse and keyboard (mouse flying) rumbled with every hit.
std::atomic<bool> s_kbmInUse{false};
// Mouse flying follows the same events, mouse against controller only (keys don't count: a
// controller player's hotkey, Left Ctrl + K, must not hand the craft back to the mouse aim)
std::atomic<bool> s_mouseOverPad{true};
// how many of the keyboard's R TRIGGER HALF keys are held (halfDoubleTap)
std::atomic<int> s_halfRKeys{0};

// whether key k is one of the keyboard's half presses of the right trigger (R TRIGGER HALF)
bool isHalfRKey(SDL_Scancode k) {
    for (const auto& b : aurora::pad::bindings_for_control(aurora::pad::ProfileTarget::keyboard(0), aurora::pad::controls().triggerR))
        if (const auto* key = b.input.control.get_if<aurora::binding::PhysicalInput::Key>(); key && key->scancode == k && isHalfPress(b.scale))
            return true;
    return false;
}

aurora::input::EventResult inputModeEvent(const aurora::input::InputEvent& e, void*) {
    using aurora::input::InputEvent;
    using Kind = aurora::input::InputSource::Kind;
    if (e.source.origin != aurora::input::InputSource::Origin::Physical) return aurora::input::EventResult::Pass;
    bool kbm = false, pad = false;
    if (e.source.kind == Kind::Keyboard) {
        if (const auto* k = e.payload.get_if<InputEvent::KeyChanged>()) {
            kbm = k->pressed && !k->repeat;
            if (!k->repeat && isHalfRKey(k->scancode))
                s_halfRKeys.store(std::max(0, s_halfRKeys.load(std::memory_order_relaxed) + (k->pressed ? 1 : -1)), std::memory_order_relaxed);
        }
    } else if (e.source.kind == Kind::Mouse) {
        if (const auto* p = e.payload.get_if<InputEvent::PointerChanged>())
            kbm = p->phase == InputEvent::PointerChanged::Phase::Down ||
                  (p->phase == InputEvent::PointerChanged::Phase::Move && std::abs(p->delta.x) + std::abs(p->delta.y) >= 3.f);
        else
            kbm = e.payload.get_if<InputEvent::Scroll>() != nullptr;
    } else if (e.source.kind == Kind::Controller) {
        if (const auto* b = e.payload.get_if<InputEvent::ButtonChanged>()) pad = b->pressed;
        else if (const auto* a = e.payload.get_if<InputEvent::AxisChanged>()) pad = std::abs(a->value) > 0.5f;
    }
    // (a mouse event in the first 0.3 s after the controller took over doesn't count: releasing the captured
    // pointer can send one)
    static std::atomic<long long> padSince{0};
    const long long nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (pad || (kbm && e.source.kind == Kind::Mouse && nowMs - padSince.load(std::memory_order_relaxed) >= 300)) {
        const bool mouse = !pad;
        if (s_mouseOverPad.exchange(mouse, std::memory_order_relaxed) != mouse) {
            if (!mouse) padSince = nowMs;
            logf("input", "mouse flying %s: the %s is in use", mouse ? "allowed" : "paused", mouse ? "mouse" : "controller");
        }
    }
    if ((kbm || pad) && s_kbmInUse.exchange(kbm, std::memory_order_relaxed) != kbm)
        logf("input", "rumble %s: the %s is in use", kbm ? "off" : "on", kbm ? "keyboard / mouse" : "controller");
    return aurora::input::EventResult::Pass;
}

void applyRumble() {  // JoystickAccess held
    const bool off = s_kbmInUse.load(std::memory_order_relaxed);
    for (u32 i = 0; i < PAD_CHANMAX; i++)
        if (const u32 want = off ? 0 : s_rumbleWant[i]; want != s_rumbleSent[i]) {
            s_rumbleSent[i] = want;
            PADControlMotor(i, want);
        }
}

// Port 1 follows the controller in use: one on no port that has a button pressed (or a trigger
// or stick pushed most of the way) takes port 1 over. Aurora's automatic assignment gives port 1
// to the first controller it saw, and the order in which SDL finds them (XInput, Bluetooth, USB
// receivers, Steam's virtual pads) is arbitrary: the user's 8BitDo on its USB receiver did nothing
// next to an Elite 2. The takeover pins port 1 to that controller in Aurora; a pin left in
// input.json (the menu saves the profiles) is undone at the next start, and a pin whose
// controller went away goes back to automatic.
bool plainStick(SDL_JoystickID id, std::set<int>* halves = nullptr, bool* hat = nullptr) {
    std::lock_guard lk(s_plainMutex);
    for (const PlainStick& p : s_plain)
        if (p.id == id) {
            if (halves) *halves = p.halves;
            if (hat) *hat = p.hat;
            return true;
        }
    return false;
}

void followActiveController() {  // JoystickAccess held
    const aurora::input::SourceId current = aurora::pad::port_controller(0);
    if (!current && aurora::pad::port_preference(0).state == aurora::pad::PortAssignment::Controller) aurora::pad::set_port_auto(0);
    static std::vector<std::pair<SDL_JoystickID, bool>> s_active;  // per gamepad: in use at the last poll
    decltype(s_active) now;
    int n = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&n);
    if (!ids) return;
    for (int i = 0; i < n; i++) {
        SDL_Gamepad* g = SDL_GetGamepadFromID(ids[i]);
        const aurora::input::SourceId src = g ? aurora::input::source_for_gamepad(ids[i]) : 0;
        if (!src) continue;
        bool active = false;
        if (std::set<int> halves; plainStick(ids[i], &halves)) {
            // (a joystick's levers and pedals rest anywhere, at an end too: only its stick and buttons count)
            for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !active; b++)
                active = !halves.count(b) && SDL_GetGamepadButton(g, SDL_GamepadButton(b));
            for (SDL_GamepadAxis a : {SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY})
                active |= std::abs(int(SDL_GetGamepadAxis(g, a))) > 24000;
        } else {
        for (int b = 0; b < SDL_GAMEPAD_BUTTON_COUNT && !active; b++) active = SDL_GetGamepadButton(g, SDL_GamepadButton(b));
        for (SDL_GamepadAxis a : {SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER})
            active |= SDL_GetGamepadAxis(g, a) > 16000;
        for (SDL_GamepadAxis a : {SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY})
            active |= std::abs(int(SDL_GetGamepadAxis(g, a))) > 24000;
        }
        // a controller seen for the first time counts as in use: one connecting with a button held
        // (or a stick resting off-centre) takes nothing over until it is let go and used again
        bool was = true;
        for (const auto& [id, act] : s_active)
            if (id == ids[i]) was = act;
        now.emplace_back(ids[i], active);
        if (!active || was || src == current) continue;
        bool otherPort = false;
        for (u32 p = 1; p < 4; p++) otherPort |= aurora::pad::port_controller(p) == src;
        if (otherPort || !aurora::pad::set_port_controller(0, src)) continue;
        logf("input", "port 1: '%s' (vid %04x, pid %04x) took over, a button was pressed", SDL_GetGamepadName(g),
             SDL_GetGamepadVendor(g), SDL_GetGamepadProduct(g));
    }
    SDL_free(ids);
    s_active = std::move(now);
}

bool s_port1PlayStation = false;  // port 1's controller is a PlayStation one (button prompts)
bool s_port1Switch = false;       // ... a Nintendo Switch one
bool s_port1GameCube = false;     // ... a GameCube one (the adapter's, Nintendo's USB one)

void port1MenuFaces(SDL_Gamepad* g);  // (below: the menu layout)

// the session log says which controller port 1 has whenever that changes (automatic or taken over)
void logPort1() {  // JoystickAccess held
    static aurora::input::SourceId s_logged = 0;
    const auto src = aurora::pad::port_controller(0);
    if (src == s_logged) return;
    s_logged = src;
    SDL_Gamepad* g = src ? SDL_GetGamepadFromID(aurora::input::gamepad_for_source(src)) : nullptr;
    const SDL_GamepadType type = g ? SDL_GetGamepadType(g) : SDL_GAMEPAD_TYPE_UNKNOWN;
    s_port1PlayStation = isPlayStation(type);
    s_port1Switch = isNintendoSwitch(type);
    s_port1GameCube = isGameCube(type);
    port1MenuFaces(g);
    const char* typeName = SDL_GetGamepadStringForType(type);
    if (g)
        logf("input", "port 1 controller: '%s' (vid %04x, pid %04x, type %s)", SDL_GetGamepadName(g), SDL_GetGamepadVendor(g),
             SDL_GetGamepadProduct(g), typeName ? typeName : "standard");
    else
        logf("input", "port 1 controller: none (keyboard only)");
}

// Aurora's stick deadzone works on each axis alone and cuts without rescaling: with its default
// (24%) an axis jumped from 0 to a quarter of its travel as the stick left the deadzone, and
// small aiming moves snapped to the axes ("jittery, not smooth": issue #9). It is turned off for
// every controller (the profile's useDeadzones, once per controller and session) and shapeStick
// applies the settings instead.
// Triggers: Aurora presses the digital L / R (the GameCube trigger's click) at the profile's
// trigger threshold (95% of the travel). A trigger rebound in the Controls page before 1.1 bound
// the click to the trigger's axis at the default threshold (0.5): full boost / brake from half
// travel on ("only full-press boosts and full brakes": issue #6). Such bindings get the
// profile's threshold here; the menu binds new ones with it (menu.cpp bindRow).
// s_curveTriggers: the port's controller has emulated triggers (not a GameCube adapter's).
bool s_curveTriggers[4] = {};
std::vector<aurora::input::SourceId> s_setUp;  // controllers set up this session
// --- the triggers' clicks on the bumpers (settings bumper_clicks) ---------------------------------
// What players set up in Dolphin for this game (issue #6): a trigger pulled all the way clicks -
// full boost, which closes the S-foils (no firing), or full brake - easy to do by accident on a
// trigger with no click to feel. With the option the triggers are analog only, over their whole
// travel (curveTrigger), and LB / RB give the clicks (Aurora reads a digital L / R as the full
// press, 180); Z (held with the stick: roll), on LB and RB by default, moves to the right stick click.
// Done in the controller's bindings, so the Controls page shows them, and undone when the option
// goes off unless the player changed them since. L / R without bindings of their own are read
// from the triggers past the profile's threshold (Aurora's emulated triggers).
using aurora::binding::Binding;
using PhysIn = aurora::binding::PhysicalInput;
bool s_bumperClicks[4];  // per port: the clicks are on the bumpers (the triggers' whole travel is analog)

Binding buttonBinding(SDL_GamepadButton b) {
    Binding x;
    x.input.control = PhysIn::GamepadButton{b};
    return x;
}
bool onlyButton(const std::vector<Binding>& list, SDL_GamepadButton b) {
    if (list.size() != 1) return false;
    const auto* gb = list[0].input.control.get_if<PhysIn::GamepadButton>();
    return gb && gb->button == b;
}
bool isButton(const Binding& x, SDL_GamepadButton b) {
    const auto* gb = x.input.control.get_if<PhysIn::GamepadButton>();
    return gb && gb->button == b;
}
// whether button b drives any GameCube control (or extended one) in the controller's bindings
bool buttonBound(aurora::pad::ProfileTarget target, SDL_GamepadButton b) {
    const auto& c = aurora::pad::controls();
    std::vector<aurora::binding::ControlId> ids{c.a,  c.b,    c.x,    c.y,     c.z,     c.start,  c.l,      c.r,      c.up,
                                                c.down, c.left, c.right, c.leftX, c.leftY, c.rightX, c.rightY, c.triggerL, c.triggerR};
    ids.insert(ids.end(), c.ext.begin(), c.ext.end());
    for (const auto id : ids)
        for (const auto& x : aurora::pad::bindings_for_control(target, id))
            if (isButton(x, b)) return true;
    return false;
}

// Z held with the stick to a side rolls the craft (checked in mission 1: Z + stick left rolled it
// past 90 degrees, the stick alone banks ~15). Aurora puts Z on RB only; a controller whose Z is
// just RB and whose LB drives nothing gets Z on LB too, so either bumper rolls (the user's layout,
// 2026-11-25). The triggers stay throttle and brake.
void rollOnBothBumpers(aurora::pad::ProfileTarget target, u32 port) {
    const auto& c = aurora::pad::controls();
    if (!onlyButton(aurora::pad::bindings_for_control(target, c.z), SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) return;
    if (buttonBound(target, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)) return;
    if (aurora::pad::set_binding(target, c.z,
                                 {buttonBinding(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER), buttonBinding(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)}))
        logf("input", "port %u: Z (roll) on LB and RB", port + 1);
}

void placeClicks(aurora::pad::ProfileTarget target, bool bumpers, u32 port) {
    const auto& c = aurora::pad::controls();
    const auto l = aurora::pad::bindings_for_control(target, c.l), r = aurora::pad::bindings_for_control(target, c.r);
    auto z = aurora::pad::bindings_for_control(target, c.z);
    if (bumpers) {
        if (onlyButton(l, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) && onlyButton(r, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) return;
        aurora::pad::set_binding(target, c.l, {buttonBinding(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)});
        aurora::pad::set_binding(target, c.r, {buttonBinding(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)});
        const auto onBumper = [](const Binding& b) {
            return isButton(b, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER) || isButton(b, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER);
        };
        if (std::erase_if(z, onBumper)) {
            if (z.empty()) z.push_back(buttonBinding(SDL_GAMEPAD_BUTTON_RIGHT_STICK));
            aurora::pad::set_binding(target, c.z, std::move(z));
        }
        logf("input", "port %u: the triggers' clicks on LB / RB, Z (roll) on the right stick click", port + 1);
    } else if (onlyButton(l, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER) && onlyButton(r, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) {
        aurora::pad::set_binding(target, c.l, {});  // read from the triggers again
        aurora::pad::set_binding(target, c.r, {});
        if (onlyButton(z, SDL_GAMEPAD_BUTTON_RIGHT_STICK))
            aurora::pad::set_binding(target, c.z, {buttonBinding(SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER),
                                                   buttonBinding(SDL_GAMEPAD_BUTTON_LEFT_SHOULDER)});
        logf("input", "port %u: the triggers' clicks back on the triggers, Z (roll) on LB and RB", port + 1);
    }
}

// A joystick with the generic layout and no bindings of the player's own: nothing on the C-stick
// (see mapPlainJoysticks).
void plainDefaults(aurora::pad::ProfileTarget target, aurora::input::SourceId src, u32 port) {
    const aurora::pad::Profile* prof = aurora::pad::profile(target);
    if (!prof || !prof->bindings.empty() || !plainStick(aurora::input::gamepad_for_source(src))) return;
    const auto& c = aurora::pad::controls();
    aurora::pad::set_binding(target, c.rightX, {});
    aurora::pad::set_binding(target, c.rightY, {});
    logf("input", "port %u: a joystick, its axes 3 and up left unbound but for the triggers (Controls binds them)", port + 1);
}

void setUpControllers() {  // JoystickAccess held
    auto& s_done = s_setUp;
    // the option changed: every controller is set up again
    static int s_bumpersApplied = -1;
    const bool bumpers = settings::get().bumperClicks;
    if (int(bumpers) != s_bumpersApplied) {
        s_bumpersApplied = int(bumpers);
        s_done.clear();
    }
    for (u32 port = 0; port < 4; port++) {
        const auto src = aurora::pad::port_controller(port);
        const auto target = aurora::pad::ProfileTarget::controller(src);
        const aurora::pad::Profile* prof = src ? aurora::pad::profile(target) : nullptr;
        const bool emulated = prof && prof->settings.emulateTriggers;
        // (port 1 without a controller: the keyboard's half presses spread the same way, issue #83;
        // its full presses come with the click, which curveTrigger leaves alone)
        s_curveTriggers[port] = emulated || (!src && port == 0);
        s_bumperClicks[port] = emulated && bumpers;
        if (!src || std::find(s_done.begin(), s_done.end(), src) != s_done.end()) continue;
        s_done.push_back(src);
        plainDefaults(target, src, port);
        aurora::pad::ProfileSettings s = prof ? prof->settings : aurora::pad::ProfileSettings{};
        if (s.useDeadzones) {
            s.useDeadzones = false;
            if (!aurora::pad::set_settings(target, s)) logf("input", "port %u: Aurora's stick deadzone could not be turned off", port + 1);
        }
        const auto& c = aurora::pad::controls();
        for (const bool left : {true, false}) {
            const float threshold = left ? s.leftTriggerThreshold : s.rightTriggerThreshold;
            auto list = aurora::pad::bindings_for_control(target, left ? c.l : c.r);
            bool changed = false;
            for (auto& b : list)
                if (const auto* ax = b.input.control.get_if<aurora::binding::PhysicalInput::GamepadAxis>();
                    ax && (ax->axis == SDL_GAMEPAD_AXIS_LEFT_TRIGGER || ax->axis == SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) &&
                    b.threshold < threshold) {
                    b.threshold = threshold;
                    changed = true;
                }
            if (changed && aurora::pad::set_binding(target, left ? c.l : c.r, std::move(list)))
                logf("input", "port %u: the %s trigger's click moved to %.0f%% of its travel (was a rebind at half)", port + 1,
                     left ? "left" : "right", threshold * 100.f);
        }
        if (s.emulateTriggers) {
            rollOnBothBumpers(target, port);
            placeClicks(target, bumpers, port);
        }
        rescaleHalfPresses(target);
    }
}

// A controller's analog trigger spread over its travel up to the click. The game takes a trigger
// through the SDK's PADClamp (values up to 30 read 0, 170 and more full: (v - 30) / 140, measured
// in flight) as an analog throttle and brake (0x7FC31D30: half a trigger = half throttle, the
// click adds the boost / full brake). Aurora reports the travel as 0-255, so the throttle was
// full at 67% and the last quarter before the click did nothing; a GameCube trigger builds up
// until it clicks. Now 4% of the travel reads 0 and the click's threshold full (170) - or the
// whole travel when the clicks are on the bumpers (wholeTravel).
void curveTrigger(u8& v, bool clicked, bool wholeTravel = false) {
    if (clicked) return;  // Aurora's full press with the click (180)
    const float t = float(v) / 255.f, full = wholeTravel ? 1.f : kTrigClick;
    v = t <= kTrigRest ? 0 : u8(std::min(170l, std::lround(30.f + (t - kTrigRest) / (full - kTrigRest) * 140.f)));
}

// R2_TRIGGER_TEST=<seconds> (automated runs, with R2_BG_PADS=1): a virtual gamepad takes port 1
// with a full right trigger, then holds it at several depths and logs what port 1 gets; then
// the right trigger's click is bound at half travel (a rebind from before 1.1) and set up again:
// at 60% the click must stay off.
void triggerTest(const PADStatus& p1) {  // JoystickAccess held
    static const double start = getenv("R2_TRIGGER_TEST") ? atof(getenv("R2_TRIGGER_TEST")) : -1.0;
    if (start < 0) return;
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() - start;
    static SDL_Joystick* joy = nullptr;
    static SDL_JoystickID id = 0;
    static int step = -1;
    constexpr int kSteps = 14, kRebind = 9;
    if (t < 0 || step >= kSteps) return;
    if (!joy) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = "Red Two trigger test pad";
        id = SDL_AttachVirtualJoystick(&desc);
        joy = id ? SDL_OpenJoystick(id) : nullptr;
        logf("input", "trigger test: virtual gamepad %s", joy ? "attached" : SDL_GetError());
        if (!joy) step = 99;
        return;
    }
    // every 0.5 s from 1 s on: set the trigger, and log what port 1 got from the previous one
    static const float depth[kSteps] = {1.f, 0.f, 0.02f, 0.25f, 0.5f, 0.75f, 0.9f, 0.94f, 0.97f, 0.f, 0.f, 0.6f, 0.97f, 0.f};
    const int now = int((t - 1.0) / 0.5);
    if (now <= step || now < 0) return;
    if (step >= 0)
        logf("input", "trigger test: right trigger at %3.0f%%: port 1 trigger R %3u, R click %d", depth[step] * 100.f,
             p1.triggerRight, int((p1.button & PAD_TRIGGER_R) != 0));
    step = now;
    if (step >= kSteps) return;
    if (step == kRebind) {  // an old rebind: the click on the trigger's axis at half travel
        const auto src = aurora::pad::port_controller(0);
        const auto target = aurora::pad::ProfileTarget::controller(src);
        aurora::binding::Binding b;
        b.input.control = aurora::binding::PhysicalInput::GamepadAxis{SDL_GAMEPAD_AXIS_RIGHT_TRIGGER,
                                                                       aurora::binding::PhysicalInput::GamepadAxis::Direction::Positive};
        const bool ok = aurora::pad::set_binding(target, aurora::pad::controls().r, {b});
        std::erase(s_setUp, src);  // set up again at the next poll
        logf("input", "trigger test: R click bound at half travel (%s), controller %llu", ok ? "ok" : "failed",
             (unsigned long long)src);
    }
    // (a virtual joystick's trigger axis spans -32768 (released) to 32767)
    SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, Sint16(std::lround(-32768.0 + depth[step] * 65535.0)));
}

// R2_BUMPER_TEST=<seconds> (automated runs, with R2_BG_PADS=1 and bumper_clicks=1): a virtual
// gamepad takes port 1; every 0.5 s from 1 s on one step (the right trigger, LB, RB, the right stick
// click), port 1's L / R / Z and triggers logged for each; halfway the option goes off (the clicks
// back on the triggers, Z on LB and RB) and the same steps run again.
void bumperTest(const PADStatus& p1) {  // JoystickAccess held
    static const double start = getenv("R2_BUMPER_TEST") ? atof(getenv("R2_BUMPER_TEST")) : -1.0;
    if (start < 0) return;
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() - start;
    static SDL_Joystick* joy = nullptr;
    static int step = -1;
    struct Step {
        const char* what;
        float rt;
        int button;  // SDL_GamepadButton held, -1 none
    };
    static const Step kSteps[] = {
        {"nothing", 0.f, -1},
        {"right trigger 50%", 0.5f, -1},
        {"right trigger 100%", 1.f, -1},
        {"RB", 0.f, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER},
        {"LB", 0.f, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER},
        {"right stick click", 0.f, SDL_GAMEPAD_BUTTON_RIGHT_STICK},
        {"nothing", 0.f, -1},
    };
    constexpr int kN = int(std::size(kSteps));
    if (t < 0 || step >= 2 * kN) return;
    if (!joy) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = "Red Two bumper test pad";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        joy = id ? SDL_OpenJoystick(id) : nullptr;
        logf("input", "bumper test: virtual gamepad %s", joy ? "attached" : SDL_GetError());
        if (!joy) step = 99;
        return;
    }
    const int now = int((t - 1.0) / 0.5);
    if (now <= step || now < 0) return;
    if (step >= 0)
        logf("input", "bumper test (option %s): %-18s -> L %d R %d Z %d, triggers %3u %3u", step < kN ? "on" : "off",
             kSteps[step % kN].what, int((p1.button & PAD_TRIGGER_L) != 0), int((p1.button & PAD_TRIGGER_R) != 0),
             int((p1.button & PAD_TRIGGER_Z) != 0), p1.triggerLeft, p1.triggerRight);
    step = now;
    if (step >= 2 * kN) return;
    if (step == kN) {
        settings::get().bumperClicks = false;
        logf("input", "bumper test: option off");
    }
    const Step& s = kSteps[step % kN];
    for (int b : {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_STICK})
        SDL_SetJoystickVirtualButton(joy, b, b == s.button);
    SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER, Sint16(std::lround(-32768.0 + s.rt * 65535.0)));
}

// R2_MENU_LAYOUT_TEST=<seconds> (automated runs, with R2_BG_PADS=1 and the real controllers hidden):
// a virtual Xbox controller presses each face button for a second, then holds B (its right one)
// while pressing START (in flight: the pause screen opens) and after, and logs what the game got
// from each step and whether the player was flying (settings menu_buttons).
void menuLayoutTest(const PADStatus& p1) {  // JoystickAccess held
    static const double start = getenv("R2_MENU_LAYOUT_TEST") ? atof(getenv("R2_MENU_LAYOUT_TEST")) : -1.0;
    if (start < 0) return;
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() - start;
    static SDL_Joystick* joy = nullptr;
    static int step = -1;
    struct Step {
        const char* what;
        int face;  // SDL_GamepadButton held, -1 none
        bool start;
    };
    static const Step kSteps[] = {
        {"nothing", -1, false},
        {"A (south)", SDL_GAMEPAD_BUTTON_SOUTH, false},
        {"B (east)", SDL_GAMEPAD_BUTTON_EAST, false},
        {"X (west)", SDL_GAMEPAD_BUTTON_WEST, false},
        {"Y (north)", SDL_GAMEPAD_BUTTON_NORTH, false},
        {"B held", SDL_GAMEPAD_BUTTON_EAST, false},
        {"B held + START", SDL_GAMEPAD_BUTTON_EAST, true},
        {"B still held", SDL_GAMEPAD_BUTTON_EAST, false},
        {"nothing", -1, false},
        {"B again", SDL_GAMEPAD_BUTTON_EAST, false},
        {"nothing", -1, false},
    };
    constexpr int kN = int(std::size(kSteps));
    if (t < 0 || step >= kN) return;
    if (!joy) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.vendor_id = 0x045E;   // an Xbox One S controller's ids: Aurora's Xbox bindings,
        desc.product_id = 0x02EA;  // SDL's Xbox labels
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = "Red Two menu layout test pad";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        joy = id ? SDL_OpenJoystick(id) : nullptr;
        logf("input", "menu layout test: virtual gamepad %s", joy ? "attached" : SDL_GetError());
        if (!joy) step = 99;
        return;
    }
    const int now = int(t - 1.0);
    if (now <= step || now < 0) return;
    if (step >= 0)
        logf("input", "menu layout test (%s): %-15s -> A %d B %d X %d Y %d START %d", playerFlying() ? "flying" : "not flying",
             kSteps[step].what, int((p1.button & PAD_BUTTON_A) != 0), int((p1.button & PAD_BUTTON_B) != 0),
             int((p1.button & PAD_BUTTON_X) != 0), int((p1.button & PAD_BUTTON_Y) != 0), int((p1.button & PAD_BUTTON_START) != 0));
    step = now;
    if (step >= kN) return;
    const Step& s = kSteps[step];
    for (int b : {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH})
        SDL_SetJoystickVirtualButton(joy, b, b == s.face);
    SDL_SetJoystickVirtualButton(joy, SDL_GAMEPAD_BUTTON_START, s.start);
}

// R2_JOYSTICK_TEST=<seconds>:hotas (with R2_MENU=1 R2_MENU_SECTION=4 R2_MENU_PAD=1 R2_MENU_BIND_TEST=joy):
// issue #109's T.Flight HOTAS 4 - stick X / Y, throttle, two toe brakes, twist, rocker, rudder; 12
// buttons, a hat - with the throttle and the pedals resting at an end and their sensors noisy; the menu's
// bind test moves it (joystickTestMove).
struct HotasTest {
    SDL_Joystick* joy = nullptr;
    int axis[8] = {0, 0, -32768, 32767, 32767, 0, 0, 0};
    int button = -1;
    u8 hat = SDL_HAT_CENTERED;
} s_hotas;
void hotasTest(const PADStatus& p1) {  // JoystickAccess held
    static const char* const e = getenv("R2_JOYSTICK_TEST");
    static const double start = e && strstr(e, ":hotas") ? atof(e) : -1.0;
    if (start < 0) return;
    static const auto t0 = std::chrono::steady_clock::now();
    if (std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < start) return;
    static bool tried = false;
    if (!tried) {
        tried = true;
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_FLIGHT_STICK;
        desc.naxes = 8;
        desc.nbuttons = 12;
        desc.nhats = 1;
        desc.vendor_id = 0x044F;
        desc.product_id = 0xFFF0;
        desc.name = "Red Two test HOTAS";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        s_hotas.joy = id ? SDL_OpenJoystick(id) : nullptr;
        logf("input", "joystick test: virtual HOTAS %s", s_hotas.joy ? "attached" : SDL_GetError());
    }
    if (!s_hotas.joy) return;
    static int noise = 0;
    noise = (noise + 1) % 2;
    for (int a = 0; a < 8; a++) {
        const int v = s_hotas.axis[a], n = a >= 2 && a <= 4 ? noise * 300 : 0;
        SDL_SetJoystickVirtualAxis(s_hotas.joy, a, Sint16(v > 0 ? v - n : v + n));
    }
    for (int b = 0; b < 12; b++) SDL_SetJoystickVirtualButton(s_hotas.joy, b, b == s_hotas.button);
    SDL_SetJoystickVirtualHat(s_hotas.joy, 0, s_hotas.hat);
    static PADStatus last{};
    if (p1.stickX != last.stickX || p1.stickY != last.stickY || p1.substickX != last.substickX || p1.substickY != last.substickY ||
        p1.triggerLeft != last.triggerLeft || p1.triggerRight != last.triggerRight || p1.button != last.button)
        logf("input", "joystick test: port 1 stick %d,%d C %d,%d L %d R %d buttons %04X", p1.stickX, p1.stickY, p1.substickX, p1.substickY,
             p1.triggerLeft, p1.triggerRight, p1.button);
    last = p1;
}

// R2_JOYSTICK_TEST=<seconds> (automated runs, with R2_BG_PADS=1 and the real controllers hidden):
// a virtual flight stick (4 axes, 8 buttons, a hat; no gamepad layout) appears, gets the generic
// one (mapPlainJoysticks) and should take port 1; then each 1 s one step - the stick right, the
// trigger (button 1), the hat up - and what port 1 got from the previous step is logged.
void joystickTest(const PADStatus& p1) {  // JoystickAccess held
    static const double start =
        getenv("R2_JOYSTICK_TEST") && !strchr(getenv("R2_JOYSTICK_TEST"), ':') ? atof(getenv("R2_JOYSTICK_TEST")) : -1.0;
    if (start < 0) return;
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() - start;
    static SDL_Joystick* joy = nullptr;
    static int step = -1;
    static const char* kWhat[] = {"nothing", "stick right", "button 1", "hat up", "nothing"};
    constexpr int kN = int(std::size(kWhat));
    if (t < 0 || step >= kN) return;
    if (!joy) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_FLIGHT_STICK;
        desc.naxes = 4;
        desc.nbuttons = 8;
        desc.nhats = 1;
        desc.vendor_id = 0x045E;  // (a SideWinder's: no gamepad layout in SDL)
        desc.product_id = 0x0038;
        desc.name = "Red Two test flight stick";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        joy = id ? SDL_OpenJoystick(id) : nullptr;
        logf("input", "joystick test: virtual flight stick %s (a gamepad to SDL: %d)", joy ? "attached" : SDL_GetError(),
             id ? int(SDL_IsGamepad(id)) : -1);
        if (!joy) step = 99;
        return;
    }
    const int now = int((t - 3.0) / 1.0);  // (3 s: the input thread maps it, Aurora takes it)
    if (now <= step || now < 0) return;
    if (step >= 0)
        logf("input", "joystick test: %s -> port 1 err %d, stick %d,%d, A %d, d-pad up %d", kWhat[step], p1.err, p1.stickX, p1.stickY,
             int((p1.button & PAD_BUTTON_A) != 0), int((p1.button & PAD_BUTTON_UP) != 0));
    step = now;
    if (step >= kN) return;
    SDL_SetJoystickVirtualAxis(joy, 0, step == 1 ? 32767 : 0);
    SDL_SetJoystickVirtualButton(joy, 0, step == 2);
    SDL_SetJoystickVirtualHat(joy, 0, step == 3 ? SDL_HAT_UP : SDL_HAT_CENTERED);
}

// R2_STICK_TEST=<seconds> (automated runs, with R2_BG_PADS=1; R2_GYRO_LOG=1 logs the craft's
// turn rate meanwhile): a virtual gamepad takes port 1 and holds its left stick right at several
// deflections, 3 s each; what port 1 got and the turn rate expected are logged for each.
void stickTest(const PADStatus& p1) {  // JoystickAccess held
    static const double start = getenv("R2_STICK_TEST") ? atof(getenv("R2_STICK_TEST")) : -1.0;
    if (start < 0) return;
    static const auto t0 = std::chrono::steady_clock::now();
    const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() - start;
    static SDL_Joystick* joy = nullptr;
    static int step = -1;
    static const float kDefl[] = {0.f, 0.2f, 0.35f, 0.5f, 0.65f, 0.8f, 0.9f, 1.f, 0.f};
    constexpr int kN = int(std::size(kDefl));
    if (step >= kN) return;
    if (!joy) {
        SDL_VirtualJoystickDesc desc;
        SDL_INIT_INTERFACE(&desc);
        desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
        desc.naxes = SDL_GAMEPAD_AXIS_COUNT;
        desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
        desc.name = "Red Two stick test pad";
        const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
        joy = id ? SDL_OpenJoystick(id) : nullptr;
        logf("input", "stick test: virtual gamepad %s", joy ? "attached" : SDL_GetError());
        if (!joy) step = 99;
        return;
    }
    if (t < 0) return;
    const int now = int(t / 3.0);
    if (now <= step) return;
    if (step >= 0) {
        s8 rx = 0, ry = 0;
        float rate = 0.f;
        mainStickToGame(kDefl[step], 0.f, rx, ry, &rate);
        logf("input", "stick test (%s): stick %3.0f%% -> port 1 x %d, turn rate expected %3.0f%%",
             settings::stickCurveName(settings::get().stickCurve), kDefl[step] * 100.f, p1.stickX, rate * 100.f);
    }
    step = now;
    if (step < kN) SDL_SetJoystickVirtualAxis(joy, SDL_GAMEPAD_AXIS_LEFTX, Sint16(std::lround(kDefl[step] * 32767.f)));
}

}  // namespace

bool scriptKeyHeld(int scancode) {  // (s_keyScript is only made at the start: R2_INPUT)
    for (const Press& k : s_keyScript)
        if (k.value && !(k.button & kScriptMouse) && int(k.button) == scancode) return true;
    return false;
}

// --- the control stick as the game takes it (issues #9, #20: "small movements barely do anything,
// then a sudden jump") ---
// The game's PADClamp (the SDK's, ClampRegion r13-0x51C0) takes 15 units off each axis and limits
// the stick to an octagon of 72 (40 each on the diagonal), and in flight the craft turns and
// pitches at half the stick's fraction up to 80% of it, then three times as steep to its maximum
// (measured for gyro.cpp: X-wing, Death Star Attack, both axes). Aurora reports a controller's
// travel as -127..127: on top of the settings' deadzone the clamp's 15 left the first quarter of
// the travel dead, 87 was full at 73% of it, and the game's steep last fifth - 40% to 100% of the
// turn rate - was a tenth of the stick's travel. Now the travel past the deadzone is the game's
// range (15 put back in front, full at full), and the rate follows the stick by settings
// stick_curve: Smooth (deflection^1.5), Linear, or the game's own curve (GameCube).
constexpr int kStickDead = 15, kStickMax = 72, kStickXY = 40;
constexpr int kSubMax = 59, kSubXY = 31;  // the C-stick's (the SDK's ClampRegion, read from the game's copy)
float gameStickResponse(float g) {  // the craft's rate (fraction of its maximum) for a stick fraction
    const float a = std::min(std::fabs(g), 1.f);
    return std::copysign(a <= 0.8f ? a * 0.5f : 0.4f + (a - 0.8f) * 3.f, g);
}
float gameStickInverse(float r) {
    const float a = std::min(std::fabs(r), 1.f);
    return std::copysign(a <= 0.4f ? a * 2.f : 0.8f + (a - 0.4f) / 3.f, r);
}
void gameStickClamp(int& x, int& y, int max = kStickMax, int xy = kStickXY) {  // the SDK's ClampStick
    const int sx = x < 0 ? -1 : 1, sy = y < 0 ? -1 : 1;
    x = std::abs(x) <= kStickDead ? 0 : std::abs(x) - kStickDead;
    y = std::abs(y) <= kStickDead ? 0 : std::abs(y) - kStickDead;
    if (x == 0 && y == 0) return;
    const int d = y <= x ? xy * x + (max - xy) * y : xy * y + (max - xy) * x;
    if (xy * max < d) {
        x = xy * max * x / d;
        y = xy * max * y / d;
    }
    x *= sx;
    y *= sy;
}

// a fraction of a stick's range (-1..1) as a raw value: the clamp's 15 in front, full at full
s8 stickRaw(float v, int max) {
    const int u = int(std::lround(std::fabs(v) * float(max)));
    return u ? s8(v < 0 ? -(kStickDead + u) : kStickDead + u) : 0;
}

void cStickToGame(float x, float y, s8& rawX, s8& rawY, float* gameX, float* gameY) {
    shapeStick(x, y, false);  // its deadzone and sensitivity
    rawX = stickRaw(x, kSubMax);
    rawY = stickRaw(y, kSubMax);
    if (gameX || gameY) {
        int cx = rawX, cy = rawY;
        gameStickClamp(cx, cy, kSubMax, kSubXY);
        if (gameX) *gameX = float(cx) / float(kSubMax);
        if (gameY) *gameY = float(cy) / float(kSubMax);
    }
}

void mainStickToGame(float x, float y, s8& rawX, s8& rawY, float* rateX, float* rateY) {
    shapeStick(x, y, true);  // deadzone and sensitivity
    const float m = std::min(1.f, std::sqrt(x * x + y * y));
    float g[2] = {0.f, 0.f};
    if (m > 0.f) {
        const auto curve = settings::get().stickCurve;
        const float target = curve == settings::StickCurve::Smooth ? std::pow(m, 1.5f) : m;
        const float n = std::sqrt(x * x + y * y);
        const float t[2] = {x / n * target, y / n * target};
        for (int i = 0; i < 2; i++) g[i] = curve == settings::StickCurve::GameCube ? t[i] : gameStickInverse(t[i]);
    }
    rawX = stickRaw(g[0], kStickMax);
    rawY = stickRaw(g[1], kStickMax);
    if (rateX || rateY) {
        int cx = rawX, cy = rawY;
        gameStickClamp(cx, cy);
        if (rateX) *rateX = gameStickResponse(float(cx) / float(kStickMax));
        if (rateY) *rateY = gameStickResponse(float(cy) / float(kStickMax));
    }
}

// A round deadzone (settings stick_deadzone) the output rescales from, so it starts at 0 at the
// deadzone's edge and keeps its direction, then the control stick's sensitivity; x, y in -1..1
// (a keyboard's diagonal reaches past 1: it stays full on both axes).
void shapeStick(float& x, float& y, bool mainStick) {
    const auto& s = settings::get();
    const float dz = float(std::clamp(mainStick ? s.stickDeadzone : s.cStickDeadzone, 0, 50)) / 100.f;
    const float sens = float(std::clamp(mainStick ? s.stickSensitivity : s.cStickSensitivity, 25, 200)) / 100.f;
    const float m = std::sqrt(x * x + y * y);
    if (m <= dz || m <= 0.f) {
        x = y = 0.f;
        return;
    }
    const float k = (m - dz) / (1.f - dz) / m * sens;
    x = std::clamp(x * k, -1.f, 1.f);
    y = std::clamp(y * k, -1.f, 1.f);
}

bool isPlayStation(int sdlGamepadType) {
    return sdlGamepadType == SDL_GAMEPAD_TYPE_PS3 || sdlGamepadType == SDL_GAMEPAD_TYPE_PS4 ||
           sdlGamepadType == SDL_GAMEPAD_TYPE_PS5;
}
bool port1PlayStation() { return s_port1PlayStation; }
bool mouseOverPad() { return s_mouseOverPad.load(std::memory_order_relaxed); }
bool isNintendoSwitch(int t) {
    return t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT ||
           t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT || t == SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR;
}
bool port1NintendoSwitch() { return s_port1Switch; }
bool isGameCube(int t) { return t == SDL_GAMEPAD_TYPE_GAMECUBE; }
bool port1GameCube() { return s_port1GameCube; }
bool port1EmulatedTriggers() { return s_curveTriggers[0]; }

JoystickAccess::JoystickAccess() : m_held(s_joyMutex.try_lock()) {}
JoystickAccess::~JoystickAccess() {
    if (m_held) s_joyMutex.unlock();
}

bool s_pads = false;  // Aurora PAD available (not with R2_NO_GFX)

void init(bool pads) {
    s_pads = pads;
    for (auto& e : s_lastPads) e.err = PAD_ERR_NO_CONTROLLER;
    if (pads) {
        defaultKeyboard();
        PADInit();
        // a port 1 pin is followActiveController's, from the last session: start automatic
        if (aurora::pad::port_preference(0).state == aurora::pad::PortAssignment::Controller)
            aurora::pad::set_port_auto(0);
        // The mouse pointer hides after 2 s without mouse input (Aurora's AutoHide; any movement,
        // click or wheel shows it again), windowed or fullscreen. A passive input layer under the
        // game's states that preference; ImGui's layer above keeps the pointer while the menu
        // has the mouse.
        (void)aurora::input::register_layer({
            .label = "red_two.pointer",
            .priority = aurora::input::kGameLayerPriority - 1,
            .onEvent = [](const aurora::input::InputEvent&, void*) { return aurora::input::EventResult::Pass; },
            .pointerMode = [](void*) { return aurora::input::PointerMode::AutoHide; },
        });
        // The clean view (hud_panels.h) hides the pointer: over every layer, it asks the ones under it (a guarded call
        // back into the router) and keeps a Relative pointer (a drag, mouse look), hiding any other
        (void)aurora::input::register_layer({
            .label = "red_two.clean_view",
            .priority = aurora::input::kImGuiLayerPriority + 101,
            .onEvent = [](const aurora::input::InputEvent&, void*) { return aurora::input::EventResult::Pass; },
            .pointerMode = [](void*) {
                using aurora::input::PointerMode;
                static bool asking = false;
                if (asking || !hudui::cleanView() || gfx::menuOpen()) return PointerMode::None;
                asking = true;
                const PointerMode under = aurora::input::pointer_mode();
                asking = false;
                return under == PointerMode::Relative ? PointerMode::Relative : PointerMode::Hidden;
            },
        });
        // Rumble off while the keyboard / mouse is in use (inputModeEvent): above every other layer,
        // so it sees each event before ImGui, a mod window or mouse flying consumes it
        (void)aurora::input::register_layer({
            .label = "red_two.input_mode",
            .priority = aurora::input::kImGuiLayerPriority + 100,
            .onEvent = inputModeEvent,
        });
        // The Passcodes screen types from the keyboard (lua_menu.cpp)
        lua::menu::registerKeyboardLayer();
        modui::registerInputLayer();  // a Lua mod's window takes the keyboard and mouse (lua_play.cpp)
        gyro::init();
        mouse::init();  // mouse flying (mouse_flight.cpp)
        freecam::init();  // the free camera's keys and mouse (Ctrl+E; free_cam.cpp)
        hangarbay::init();  // a hangar bay's mouse: orbit, zoom, clicks (hangar_bay.cpp)
        cutscene::init();  // Esc skips a custom cutscene (cutscene.cpp)
        control::init();  // mouse look for a pad-driven walker (control.cpp), over the free camera
        std::thread(joystickThread).detach();
        scanTest();
    }
    if (const char* s = getenv("R2_INPUT")) parseScript(s);
    if (const char* s = getenv("R2_INPUT_UNTIL")) s_until = s;
    s_ready = true;
}

void rumble(int chan, u32 cmd) {
    if (!s_pads || chan < 0 || chan > 3) return;
    s_rumbleWant[chan] = cmd;
    if (JoystickAccess joy; joy) applyRumble();  // else at the next poll
}

namespace {
PADStatus s_port1Game{};  // port 1 as the last poll shaped it (the trigger meter)
u64 s_port1Tb = 0;

void curvePort(PADStatus& e, int i) {
    if (!s_curveTriggers[i]) return;
    curveTrigger(e.triggerLeft, e.button & PAD_TRIGGER_L, s_bumperClicks[i]);
    curveTrigger(e.triggerRight, e.button & PAD_TRIGGER_R, s_bumperClicks[i]);
}

// R TRIGGER HALF's key tapped twice quickly (settings half_double_tap): the second press, while
// held, is the full R trigger with its click - the keyboard closes the S-foils without reaching for
// the full-press key. A press counts when the key is down and the game gets the half press from
// it (a mod window or the menu that took the key gives the game nothing: no press).
void halfDoubleTap(PADStatus& e) {
    static bool s_was = false, s_full = false;
    static u64 s_lastPress = 0;
    const bool on = settings::get().halfDoubleTap && e.err == PAD_ERR_NONE;
    const bool half = on && s_halfRKeys.load(std::memory_order_relaxed) > 0 && e.triggerRight > 0 && !(e.button & PAD_TRIGGER_R);
    if (half && !s_was) {
        const u64 now = tbNow();
        s_full = s_lastPress && now - s_lastPress < kTbClock / 4;  // (within 0.25 s of the last press)
        s_lastPress = s_full ? 0 : now;  // (a third tap starts over)
        if (s_full) logf("input", "R TRIGGER HALF tapped twice: the full R trigger");
    }
    if (!half) s_full = false;
    s_was = half;
    if (s_full) {
        e.button |= PAD_TRIGGER_R;
        e.triggerRight = 255;
    }
}

// --- the game's menus by the buttons' labels (settings menu_buttons, issue #85) ----------------
// Controls rebound for flight moved the game's own menus with them: with A on a trigger, nothing
// on the face confirmed, and an Xbox pad went back with X (Aurora's GameCube-shaped default puts
// GameCube B on X). With the setting on, whenever the player is not flying (the front end, the
// hangar, the pause screen, cutscenes, results) a controller's four face buttons are read by
// their labels: A / Cross is the game's A (accept), B / Circle its B (back), X / Square X,
// Y / Triangle Y - on a Switch controller its A (the right one) accepts, a GameCube controller
// stays as it is. Other buttons, the sticks and the keyboard keep their bindings. Flying, the
// bindings apply as they are. A face button held across a switch stays muted until it is let go:
// fire held while pausing must not turn into B, which closes the pause screen again.
constexpr SDL_GamepadButton kFace[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
                                        SDL_GAMEPAD_BUTTON_NORTH};
constexpr u16 kFaceBits = PAD_BUTTON_A | PAD_BUTTON_B | PAD_BUTTON_X | PAD_BUTTON_Y;
bool s_menuLayout[PAD_CHANMAX] = {};
u8 s_facesMuted[PAD_CHANMAX] = {};
SDL_GamepadButton s_port1MenuFace[4] = {SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST,
                                        SDL_GAMEPAD_BUTTON_NORTH};  // GameCube A, B, X, Y (button prompts)

// the game's button (A / B / X / Y) a face button stands for in the menus: by its label, else
// by its place on an Xbox pad
u16 menuBit(SDL_Gamepad* g, int face) {
    switch (SDL_GetGamepadButtonLabel(g, kFace[face])) {
    case SDL_GAMEPAD_BUTTON_LABEL_A:
    case SDL_GAMEPAD_BUTTON_LABEL_CROSS: return PAD_BUTTON_A;
    case SDL_GAMEPAD_BUTTON_LABEL_B:
    case SDL_GAMEPAD_BUTTON_LABEL_CIRCLE: return PAD_BUTTON_B;
    case SDL_GAMEPAD_BUTTON_LABEL_X:
    case SDL_GAMEPAD_BUTTON_LABEL_SQUARE: return PAD_BUTTON_X;
    case SDL_GAMEPAD_BUTTON_LABEL_Y:
    case SDL_GAMEPAD_BUTTON_LABEL_TRIANGLE: return PAD_BUTTON_Y;
    default: break;
    }
    constexpr u16 kXbox[4] = {PAD_BUTTON_A, PAD_BUTTON_B, PAD_BUTTON_X, PAD_BUTTON_Y};
    return kXbox[face];
}

void port1MenuFaces(SDL_Gamepad* g) {  // JoystickAccess held
    constexpr u16 kGc[4] = {PAD_BUTTON_A, PAD_BUTTON_B, PAD_BUTTON_X, PAD_BUTTON_Y};
    for (int b = 0; b < 4; b++) {
        s_port1MenuFace[b] = kFace[b];
        if (g)
            for (int f = 0; f < 4; f++)
                if (menuBit(g, f) == kGc[b]) s_port1MenuFace[b] = kFace[f];
    }
}

void menuLayout(PADStatus* st) {  // JoystickAccess held
    const bool want = settings::get().menuButtons && !playerFlying();
    const auto& c = aurora::pad::controls();
    const std::pair<aurora::binding::ControlId, u16> controls[] = {
        {c.a, PAD_BUTTON_A},         {c.b, PAD_BUTTON_B},         {c.x, PAD_BUTTON_X},          {c.y, PAD_BUTTON_Y},
        {c.z, PAD_TRIGGER_Z},        {c.start, PAD_BUTTON_START}, {c.l, PAD_TRIGGER_L},         {c.r, PAD_TRIGGER_R},
        {c.up, PAD_BUTTON_UP},       {c.down, PAD_BUTTON_DOWN},   {c.left, PAD_BUTTON_LEFT},    {c.right, PAD_BUTTON_RIGHT}};
    for (int i = 0; i < PAD_CHANMAX; i++) {
        PADStatus& e = st[i];
        const auto src = aurora::pad::port_controller(u32(i));
        SDL_Gamepad* g = src && e.err == PAD_ERR_NONE ? SDL_GetGamepadFromID(aurora::input::gamepad_for_source(src)) : nullptr;
        if (!g) {
            s_menuLayout[i] = want;
            s_facesMuted[i] = 0;
            continue;
        }
        u8 down = 0;
        for (int f = 0; f < 4; f++)
            if (SDL_GetGamepadButton(g, kFace[f])) down |= u8(1 << f);
        if (want != s_menuLayout[i]) {
            s_menuLayout[i] = want;
            s_facesMuted[i] = down;
        }
        s_facesMuted[i] &= down;
        if (!want && !s_facesMuted[i]) continue;  // flying: the bindings as they are
        // what each face button gives the game through the bindings, and the game's buttons bound
        // to face buttons only
        u16 viaFace[4] = {}, faceOnly = 0;
        for (const auto& [id, bit] : controls) {
            bool face = false, other = false;
            for (const Binding& b : aurora::pad::bindings_for_control(aurora::pad::ProfileTarget::controller(src), id)) {
                int f = -1;
                if (const auto* gb = b.input.control.get_if<PhysIn::GamepadButton>())
                    for (int k = 0; k < 4; k++)
                        if (gb->button == kFace[k]) f = k;
                if (f >= 0) {
                    viaFace[f] |= bit;
                    face = true;
                } else {
                    other = true;
                }
            }
            if (face && !other) faceOnly |= bit;
        }
        u16 drop = 0;  // what the muted faces press through the bindings
        for (int f = 0; f < 4; f++)
            if (s_facesMuted[i] & (1 << f)) drop |= viaFace[f];
        if (!want) {  // flying, with a face button still held from the menus
            e.button = u16(e.button & ~(drop & faceOnly));
            continue;
        }
        u16 bits = 0, viaDown = 0;  // (viaDown: what the controller's held faces press through the bindings)
        for (int f = 0; f < 4; f++) {
            if ((down & ~s_facesMuted[i]) & (1 << f)) bits |= menuBit(g, f);
            if (down & (1 << f)) viaDown |= viaFace[f];
        }
        // the face buttons' game buttons from anything else - the keyboard's and the mouse's bindings (a click is A:
        // the intro, cutscenes) - stay: Aurora's layers already decided what reaches them (a mod window, the free camera)
        const u16 other = u16(e.button & (kFaceBits | faceOnly) & ~viaDown);
        e.button = u16((e.button & ~(kFaceBits | faceOnly)) | bits | other);
        if (faceOnly & PAD_TRIGGER_L) e.triggerLeft = 0;  // (a face bound to the trigger: its analog value too)
        if (faceOnly & PAD_TRIGGER_R) e.triggerRight = 0;
    }
}
}  // namespace

void joystickTestMove(int axis, int value, int button, unsigned char hat) {
    if (axis >= 0 && axis < 8) s_hotas.axis[axis] = value;
    s_hotas.button = button;
    s_hotas.hat = hat;
}

int menuFace(int gcButton) {
    return settings::get().menuButtons && gcButton >= 0 && gcButton < 4 ? int(s_port1MenuFace[gcButton]) : -1;
}

bool isJoystick(unsigned id) { return plainStick(id); }
bool stickNavigates(unsigned id) {
    bool hat = false;
    return !plainStick(id, nullptr, &hat) || !hat;
}
namespace {
// a PlainStick name ("Button 11", "Axis 7 +", "Axis 7", "Hat up") as the player reads it
std::string plainShown(const std::string& s) {
    const auto starts = [&s](const char* p) { return s.rfind(p, 0) == 0; };
    if (starts("Button ")) return lang::text("INPUT_JOY_BUTTON", {s.substr(7)});
    if (starts("Axis ")) {
        const std::string n = s.substr(5);
        const bool sign = n.size() > 2 && n[n.size() - 2] == ' ';
        if (!sign) return lang::text("INPUT_JOY_AXIS", {n});
        return lang::text(n.back() == '+' ? "INPUT_JOY_AXIS_PLUS" : "INPUT_JOY_AXIS_MINUS", {n.substr(0, n.size() - 2)});
    }
    if (s == "Hat up") return lang::text("INPUT_JOY_HAT_UP");
    if (s == "Hat right") return lang::text("INPUT_JOY_HAT_RIGHT");
    if (s == "Hat down") return lang::text("INPUT_JOY_HAT_DOWN");
    if (s == "Hat left") return lang::text("INPUT_JOY_HAT_LEFT");
    return s;
}
}  // namespace
std::string joystickInputLabel(unsigned id, int button, int axis, int direction) {
    std::lock_guard lk(s_plainMutex);
    for (const PlainStick& p : s_plain) {
        if (p.id != id) continue;
        if (button >= 0) {
            const auto it = p.buttons.find(button);
            return it != p.buttons.end() ? plainShown(it->second) : std::string();
        }
        const auto it = p.axes.find(axis);
        if (it == p.axes.end()) return {};
        if (direction < 0) return plainShown(it->second.second);
        std::string s = it->second.first;
        if (direction == 0 && s.size() > 2) s.resize(s.size() - 2);  // (the whole axis: without its sign)
        return plainShown(s);
    }
    return {};
}
void bindingsReset() { s_setUp.clear(); }

void rescaleHalfPresses() {
    if (!s_ready || !s_pads) return;
    rescaleHalfPresses(aurora::pad::ProfileTarget::keyboard(0));
    for (u32 port = 0; port < 4; port++)
        if (const auto src = aurora::pad::port_controller(port)) rescaleHalfPresses(aurora::pad::ProfileTarget::controller(src));
    aurora::pad::save_profiles();
}

int port1Triggers(TriggerView& v) {
    if (!s_ready || !s_pads) return 0;
    JoystickAccess joy;
    if (!joy) return -1;
    const auto src = aurora::pad::port_controller(0);
    SDL_Gamepad* g = src ? SDL_GetGamepadFromID(aurora::input::gamepad_for_source(src)) : nullptr;
    if (!g) return 0;
    PADStatus p = s_port1Game;
    if (!s_port1Tb || tbNow() - s_port1Tb > kTbClock / 10) {  // no game reading the pads (the launcher)
        setUpControllers();
        PADStatus st[PAD_CHANMAX] = {};
        PADRead(st);
        curvePort(st[0], 0);
        p = st[0];
    }
    const aurora::pad::Profile* prof = aurora::pad::profile(aurora::pad::ProfileTarget::controller(src));
    for (int i = 0; i < 2; i++) {
        v.travel[i] = float(SDL_GetGamepadAxis(g, i ? SDL_GAMEPAD_AXIS_RIGHT_TRIGGER : SDL_GAMEPAD_AXIS_LEFT_TRIGGER)) / 32767.f;
        v.analog[i] = i ? p.triggerRight : p.triggerLeft;
        v.click[i] = p.button & (i ? PAD_TRIGGER_R : PAD_TRIGGER_L);
        v.clickAt[i] = !prof || !prof->settings.emulateTriggers || s_bumperClicks[0] ? 0.f
                       : i ? prof->settings.rightTriggerThreshold : prof->settings.leftTriggerThreshold;
    }
    return 1;
}

void poll() {
    if (!s_ready) return;
    s_vblank++;
    PADStatus st[PAD_CHANMAX] = {};
    // the sticks' deadzone and sensitivity (settings) and the triggers' travel, then gyro aiming
    // on port 1's main stick (its own scale: not through the thumb's deadzone and sensitivity)
    auto shape = [&st] {
        for (int i = 0; i < PAD_CHANMAX; i++)
            if (auto& e = st[i]; e.err == PAD_ERR_NONE) {
                mainStickToGame(float(e.stickX) / 127.f, float(e.stickY) / 127.f, e.stickX, e.stickY);
                // Invert Y (settings invert_y, issue #59): the game dives with the stick up, like a
                // plane's; flipped only while flying, so menus keep up = up (gyro aiming has its own)
                if (settings::get().invertY && playerFlying()) e.stickY = s8(std::clamp(-int(e.stickY), -127, 127));
                cStickToGame(float(e.substickX) / 127.f, float(e.substickY) / 127.f, e.substickX, e.substickY);
                curvePort(e, i);
            }
        s_port1Game = st[0];
        s_port1Tb = tbNow();
    };
    if (!s_pads) {
        for (auto& e : st) e.err = PAD_ERR_NO_CONTROLLER;
    } else if (JoystickAccess joy; joy) {
        followActiveController();
        logPort1();
        setUpControllers();
        PADRead(st);
        halfDoubleTap(st[0]);
        menuLayout(st);  // the game's menus by the face buttons' labels
        if (s_curveTriggers[0] && st[0].err == PAD_ERR_NONE) {  // (the test's log: after the curve)
            PADStatus p1 = st[0];
            curveTrigger(p1.triggerRight, p1.button & PAD_TRIGGER_R);
            triggerTest(p1);
        } else {
            triggerTest(st[0]);
        }
        memcpy(s_lastPads, st, sizeof st);
        applyRumble();
        shape();
        bumperTest(st[0]);
        menuLayoutTest(st[0]);
        stickTest(st[0]);
        joystickTest(st[0]);
        hotasTest(st[0]);
        gyro::apply(st[0], true);
        control::padBeforeMouse(st[0]);  // (control.cpp: the sticks without the mouse)
        mouse::apply(st[0]);
    } else {
        memcpy(st, s_lastPads, sizeof st);
        shape();
        gyro::apply(st[0], false);
        control::padBeforeMouse(st[0]);  // (control.cpp: the sticks without the mouse)
        mouse::apply(st[0]);
    }
    // a hotkey's modifier (Back) is down, or a hotkey just fired: its buttons are not the game's
    if (hotkeys::muteGame())
        for (auto& e : st) {
            e.button = 0;
            e.triggerLeft = e.triggerRight = 0;
        }
    gfx::touchApply(&st[0]);  // on-screen touch controls (Android), with or without a controller
    u32 scripted = 0;
    // script times count 59.94 Hz retraces, whatever the retrace rate (settings fps; it also
    // changes while a cinematic is skipped)
    static double scriptTime = 0;
    scriptTime += (60000.0 / 1001.0) / viRate();
    const u64 t = u64(scriptTime);
    u8 trigL = 0, trigR = 0;
    if (!s_until.empty() && nav::currentScreen() == s_until) {
        logf("input", "R2_INPUT_UNTIL: on %s, script stopped", s_until.c_str());
        s_until.clear();
        s_script.clear();
        for (auto& k : s_keyScript) k.start = k.frames = 0;  // (a held key gets its key-up below)
    }
    for (auto& p : s_script)
        if (t >= p.start && t < p.start + p.frames) {
            scripted |= p.button;
            if (p.button == kTrigL) trigL = std::max(trigL, p.value);
            if (p.button == kTrigR) trigR = std::max(trigR, p.value);
        }
    for (auto& k : s_keyScript)
        if (const bool down = t >= k.start && t < k.start + k.frames; down != (k.value != 0)) {
            k.value = down;
            SDL_Event e{};
            if (k.button & kScriptMouse) {  // a mouse button, pressed at the window's middle
                int w = 0, h = 0;
                if (aurora_get_window()) SDL_GetWindowSize(aurora_get_window(), &w, &h);
                e.type = down ? SDL_EVENT_MOUSE_BUTTON_DOWN : SDL_EVENT_MOUSE_BUTTON_UP;
                e.button.timestamp = SDL_GetTicksNS();
                e.button.windowID = aurora_get_window() ? SDL_GetWindowID(aurora_get_window()) : 0;
                e.button.button = u8(k.button & 0xFF);
                e.button.down = down;
                e.button.clicks = 1;
                e.button.x = float(w) * 0.5f, e.button.y = float(h) * 0.5f;
                SDL_PushEvent(&e);
                logf("input", "script: mouse button %u %s", unsigned(e.button.button), down ? "down" : "up");
                continue;
            }
            e.type = down ? SDL_EVENT_KEY_DOWN : SDL_EVENT_KEY_UP;
            e.key.timestamp = SDL_GetTicksNS();
            e.key.windowID = aurora_get_window() ? SDL_GetWindowID(aurora_get_window()) : 0;
            e.key.scancode = SDL_Scancode(k.button);
            e.key.key = SDL_GetKeyFromScancode(e.key.scancode, SDL_KMOD_NONE, false);
            e.key.down = down;
            SDL_PushEvent(&e);
            logf("input", "script: key %s %s", SDL_GetScancodeName(e.key.scancode), down ? "down" : "up");
        }
    static u32 scriptedWas = 0;  // (a scripted press starting is logged: latency tests, R2_AUDIO_LOG)
    if (scripted & ~scriptedWas) logf("input", "script: buttons %04X down", unsigned(scripted & ~scriptedWas));
    // tools' scripted presses (ext.h padScript): buttons, sticks and analog triggers
    if (ext::padScript) {
        ext::PadPress pp{0, trigL, trigR};
        ext::padScript(pp);
        scripted |= pp.buttons;
        trigL = pp.trigL, trigR = pp.trigR;
    }
    // Enter with the free camera on (free_cam.cpp): the pause menu still opens
    if (freecam::startPulse()) scripted |= 0x1000;
    scriptedWas = scripted;
    if (scripted) {
        st[0].err = PAD_ERR_NONE;
        st[0].button |= u16(scripted);
        if (scripted & kTrigL) st[0].triggerLeft = trigL;
        if (scripted & kTrigR) st[0].triggerRight = trigR;
        // (a scripted stick stands for a thumb on it: Invert Y applies as in shape)
        const bool flipY = settings::get().invertY && playerFlying();
        if (scripted & kStickUp) st[0].stickY = flipY ? -127 : 127;
        if (scripted & kStickDown) st[0].stickY = flipY ? 127 : -127;
        if (scripted & kStickLeft) st[0].stickX = -127;
        if (scripted & kStickRight) st[0].stickX = 127;
    }
    static const bool padLog = envFlag("R2_PAD_LOG");
    if (padLog && s_vblank % 30 == 0) {
        for (int i = 0; i < 2; i++) {
            const auto src = s_pads ? aurora::pad::port_controller(u32(i)) : 0;
            logf("pad", "port %d: err %d buttons %04X stick %d,%d c %d,%d triggers %u,%u controller %llu", i, st[i].err,
                 st[i].button, st[i].stickX, st[i].stickY, st[i].substickX, st[i].substickY, st[i].triggerLeft,
                 st[i].triggerRight, (unsigned long long)src);
        }
    }
    // a mod's wingman prompt (hud.prompt, wingman_cmd.cpp) takes the d-pad while it is open
    wingcmd::filterPad(st[0]);
    // an object driven with the pad (control.cpp, control.take input = "pad") takes the sticks, A / B / X / Y / Z, L / R
    control::filterPad(st[0]);
    // a custom cutscene (cutscene.cpp): B / START skip it, and the game sees idle controls meanwhile
    cutscene::filterPad(st[0]);
    // your craft stunned by ion shots (player_ion.cpp, player.set_ion_stun): it keeps its momentum, then drifts slowly; no buttons but START
    lua::playerion::filterPad(st[0]);
    // the tools see the controllers (ext::padPoll); a full-screen picture over the game (ext::screenTaken) leaves
    // the game idle controllers
    ext::padPoll(st[0].err == PAD_ERR_NONE ? st[0].button : 0);
    // (a Lua mod's window or hold has the controllers too: lua_play.cpp)
    // (a screen over the game's pause (ext::pauseCovered): the pause menu under it, rows hidden, takes no presses; 2026-12-03)
    const bool menuOpen = gfx::menuOpen() || modui::capturesInput() || ext::screenTaken() ||
                          (ext::pauseCovered() && peekGuest32(gaddr::kGameState) == 2);
    // After the menu closes, a controller stays idle until its buttons are let go: B (which
    // closes the menu) or A must not reach the game as a press.
    static bool heldFromMenu[PAD_CHANMAX] = {};
    for (int i = 0; i < PAD_CHANMAX; i++) {
        PadState& p = padState(i);
        const bool menu = menuOpen || (i == 0 && coopmenu::keysHeld());  // (letters, not buttons)
        if (menu) heldFromMenu[i] = true;
        else if (heldFromMenu[i] && (st[i].err != PAD_ERR_NONE || (st[i].button & 0x1F7F) == 0)) heldFromMenu[i] = false;
        const bool idle = menu || heldFromMenu[i];
        if (st[i].err == PAD_ERR_NO_CONTROLLER || idle) {
            // Port 1 always has a controller: the game asks for one otherwise.
            p.connected = i == 0 || (idle && st[i].err != PAD_ERR_NO_CONTROLLER);
            p.buttons = 0x0080;
            p.stickX = p.stickY = p.substickX = p.substickY = 0x80;
            p.triggerL = p.triggerR = 0;
            continue;
        }
        p.connected = true;
        p.buttons = u16((st[i].button & 0x1F7F) | 0x0080);  // PAD_USE_ORIGIN
        p.stickX = u8(st[i].stickX + 128);
        p.stickY = u8(st[i].stickY + 128);
        p.substickX = u8(st[i].substickX + 128);
        p.substickY = u8(st[i].substickY + 128);
        p.triggerL = st[i].triggerLeft;
        p.triggerR = st[i].triggerRight;
    }
    // RS hold-to-lock missiles (locking_rocket.cpp): port 1's buttons as the game gets them (B held / let go)
    lockrocket::notePad(padState(0).buttons);
    padState(0).buttons &= u16(~lockrocket::eaten());  // (our own weapons' triggers: not the game's too)
}

}  // namespace rt::input
