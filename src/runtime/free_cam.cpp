// The free cam (free_cam.h): Blender's viewport controls, built on the camera API (camera_api.h).
#include "free_cam.h"

#include "cam_keys.h"
#include "ext.h"
#include "lang.h"
#include "mod_ui.h"
#include "card_icons.h"
#include "gfx/mod_tray.h"
#include "runtime.h"

#include <aurora/input.hpp>
#include <aurora/pad.hpp>
#include <imgui.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_video.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <iterator>
#include <mutex>
#include <string>

namespace rt::gfx {
void toast(const std::string& text);  // gfx/menu.cpp
}

namespace rt::freecam {
namespace {

using cam::Cam;
using cam::kDeg;
using cam::kMaxPitch;
using cam::kPi;
using cam::V3;

constexpr double kOrbitRadPerPixel = 0.0065;  // ~0.37 degrees a pixel (Blender's turntable feel)
constexpr double kLookRadPerPixel = 0.0025;   // fly: mouse look
constexpr double kStepOrbit = 15.0 * kDeg;    // Numpad 4 / 6 / 8 / 2
constexpr double kSmoothSteps[] = {0.0, 0.1, 0.25, 0.5, 1.0, 2.0};
constexpr double kMinOrbitDist = 5.0;
// the middle-drag orbit with nothing selected circles a point at most this far in front of the camera, however far
// zooming has put the orbit point (2026-12-08: orbit distances of 14000+ swung the eye across the map)
constexpr double kFreeOrbitDist = 400.0;
// pan (Shift + middle drag): the orbit point follows the mouse (Blender), so it scales with the zoom; worked out at
// most at the terrain's draw distance (a very far orbit point would fly)
constexpr double kMaxPanDist = 8000.0;
// a pointer jump of more than this in one frame is dropped (the mouse warping in relative mode)
constexpr double kWildPx = 300.0;

enum class Drag { None, Orbit, Pan, Zoom };

std::mutex s_mu;  // the input state below
Drag s_drag = Drag::None;
double s_dragDx = 0, s_dragDy = 0;  // pixels since the last frame (orbit / pan / zoom drag)
double s_lookDx = 0, s_lookDy = 0;  // fly
double s_wheel = 0;                  // notches, + = up (zoom in); a fine-scrolling wheel sends parts of one
float s_winH = 1080.f, s_winW = 1920.f;
float s_mouseX = -1, s_mouseY = -1;  // the pointer (window pixels)
bool s_click = false, s_clickRight = false;  // a press in the world to hand to the tools and count (window pixels)
float s_clickX = 0, s_clickY = 0;
bool s_walk = false;
Cam s_walkStart;
double s_walkSpeed = 100.0;         // units a second (the X-wing cruises at ~183)
bool s_startArmed = false;          // a modifier START key (Alt) is down with no mouse press yet: START on its release
u32 s_session = 0;                  // the camera API's session this controller started on
// the panel's settings
double s_zoomPart = 0.06;  // "Zoom speed": x the distance a notch
double s_zoomStep = 100.0; // "Zoom step": units a notch, at least
double s_panSpeed = 2.0;   // "Pan speed"
float s_panelRect[4] = {0, 0, 0, 0};
float s_panelBottom = 40.f;

std::atomic<bool> s_walkFlag{false}, s_dragFlag{false}, s_leftHeld{false};
std::atomic<bool> s_panel{true};  // the panel on the right (N, like Blender's sidebar)
std::atomic<bool> s_panelBeforeWalk{false};  // flying hides the panel; it comes back after
// The player's START key while the camera has the keyboard: START held for this many controller polls
constexpr int kStartPulsePolls = 4;
std::atomic<int> s_startPulse{0};

// zoom: the eye moves along the view for every wheel notch: the panel's "Zoom speed" part of the distance to what
// you look at (the selected object's near side, else the orbit point), never less than its "Zoom step", so it is
// quick far out and fine up close; it never stops at the orbit point (going past it pushes it ahead)
double zoomStep(double dist) { return std::max(s_zoomStep, s_zoomPart * dist); }
void zoom(Cam& c, double notches, double step) {
    const V3 f = cam::forward(c.yaw, c.pitch);
    const double move = step * notches;
    c.eye = c.eye + f * move;
    c.dist = std::clamp(c.dist - move, kMinOrbitDist, 200000.0);
}
// orbit around the orbit point: heading and pitch change, the point stays
void orbit(Cam& c, double dyaw, double dpitch) {
    const V3 p = cam::pivot(c);
    c.yaw = cam::wrapAngle(c.yaw + dyaw);
    c.pitch = std::clamp(c.pitch + dpitch, -kMaxPitch, kMaxPitch);
    c.eye = p - cam::forward(c.yaw, c.pitch) * c.dist;
}
// orbit around a point that need not be ahead (the selected object, Blender's "orbit around selection"): the eye
// swings round it by the same turn the view takes, so the object keeps its spot on screen
void orbitAround(Cam& c, V3 p, double dyaw, double dpitch) {
    const double yaw = cam::wrapAngle(c.yaw + dyaw), pitch = std::clamp(c.pitch + dpitch, -kMaxPitch, kMaxPitch);
    V3 v = cam::turn(c.eye - p, V3{0, 1, 0}, dyaw);  // (forward(yaw + d) = forward(yaw) turned d about +y)
    const V3 f0 = cam::forward(yaw, c.pitch), f1 = cam::forward(yaw, pitch);
    const V3 ax = cam::cross(f0, f1);
    if (cam::len(ax) > 1e-9) v = cam::turn(v, cam::norm(ax), std::acos(std::clamp(cam::dot(f0, f1), -1.0, 1.0)));
    c.eye = p + v, c.yaw = yaw, c.pitch = pitch;
}

void claimPointer() {
    const bool walk = s_walkFlag, drag = s_dragFlag;
    cam::holdPointer(cam::kHoldController, walk || drag || s_leftHeld, drag);
}

// whether s is a keyboard key bound to the game's START on port 1 (Enter when nothing is bound)
bool isStartKey(SDL_Scancode s) {
    using aurora::binding::PhysicalInput;
    const auto list = aurora::pad::bindings_for_control(aurora::pad::ProfileTarget::keyboard(0), aurora::pad::controls().start);
    bool anyKey = false;
    for (const auto& b : list)
        if (const auto* k = b.input.control.get_if<PhysicalInput::Key>()) {
            anyKey = true;
            if (k->scancode == s) return true;
        }
    return !anyKey && (s == SDL_SCANCODE_RETURN || s == SDL_SCANCODE_KP_ENTER);
}
bool isModifierKey(SDL_Scancode s) {
    return s == SDL_SCANCODE_LALT || s == SDL_SCANCODE_RALT || s == SDL_SCANCODE_LCTRL || s == SDL_SCANCODE_RCTRL ||
           s == SDL_SCANCODE_LSHIFT || s == SDL_SCANCODE_RSHIFT;
}
bool isNum(SDL_Scancode s, int& n) {  // numpad digit, or the number row (Emulate Numpad)
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9) return n = int(s - SDL_SCANCODE_KP_1) + 1, true;
    if (s == SDL_SCANCODE_KP_0) return n = 0, true;
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return n = int(s - SDL_SCANCODE_1) + 1, true;
    if (s == SDL_SCANCODE_0) return n = 0, true;
    return false;
}
std::string withKey(const std::string& text, int k) { return text + " (" + camkeys::label(k) + ")"; }

// ---- actions (any thread; never with s_mu held: they call the camera API) ----------------------------------------
void startWalk() {
    Cam start;
    cam::navigate(cam::kLetGoLock | cam::kLeaveLook, [&](Cam& c) { start = c; });
    {
        std::lock_guard lk(s_mu);
        s_walk = true;
        s_walkStart = start;
        s_lookDx = s_lookDy = 0;
    }
    s_walkFlag = true;
    s_panelBeforeWalk = s_panel.exchange(false);
    claimPointer();
    using namespace camkeys;
    gfx::toast(lang::text("FREECAM_TOAST_FLY", {labelUpper(FlyForward), labelUpper(FlyLeft), labelUpper(FlyBack), labelUpper(FlyRight),
                                                 labelUpper(FlyDown), labelUpper(FlyUp), labelUpper(FlyFaster), labelUpper(FlySlower),
                                                 labelUpper(PauseWorld), labelUpper(FreeCam)}));
}
void endWalk(bool keep) {
    Cam start;
    {
        std::lock_guard lk(s_mu);
        if (!s_walk) return;
        s_walk = false;
        start = s_walkStart;
    }
    s_walkFlag = false;
    if (s_panelBeforeWalk.exchange(false)) s_panel = true;
    claimPointer();
    if (!keep) cam::navigate(0, [&](Cam& c) { c = start; });
}
void togglePause() {
    const bool on = !cam::pauseWorld();
    cam::setWorldPaused(on);
    gfx::toast(lang::text(on ? "FREECAM_WORLD_PAUSED" : "FREECAM_WORLD_RUNS"));
}
void stepSmoothing(int dir) {
    const double now = cam::smoothing();
    int i = 0;
    for (int k = 0; k < int(std::size(kSmoothSteps)); k++)
        if (now >= kSmoothSteps[k] - 1e-6) i = k;
    i = std::clamp(i + dir, 0, int(std::size(kSmoothSteps)) - 1);
    cam::setSmoothing(kSmoothSteps[i]);
    char b[32];
    snprintf(b, sizeof b, "%.2f", kSmoothSteps[i]);
    gfx::toast(lang::text("FREECAM_TOAST_SMOOTHING", {b}));
}
// Blender's numpad views: (x, y, z) = game (x, -z, y), so Front looks along -z and Top down -y
void numpadView(int n, bool other) {
    cam::navigate(cam::kLetGoLock | cam::kLeaveLook, [&](Cam& e) {
        if (n == 1 || n == 3 || n == 7) {
            const V3 p = cam::pivot(e);
            if (n == 1) e.yaw = other ? 0.0 : kPi, e.pitch = 0.0;               // front: along -z (back: +z)
            else if (n == 3) e.yaw = other ? kPi / 2 : -kPi / 2, e.pitch = 0.0;  // right: along -x (left: +x)
            else e.yaw = kPi, e.pitch = other ? kMaxPitch : -kMaxPitch;          // top: down (bottom: up)
            e.eye = p - cam::forward(e.yaw, e.pitch) * e.dist;
        } else if (n == 4) orbit(e, kStepOrbit, 0);
        else if (n == 6) orbit(e, -kStepOrbit, 0);
        else if (n == 8) orbit(e, 0, kStepOrbit);
        else if (n == 2) orbit(e, 0, -kStepOrbit);
        else if (n == 9) orbit(e, kPi, 0);
    });
}
void escape() {
    if (cam::lookingThrough()) cam::lookThrough(false);
    else cam::select(0), cam::lockObject(0);  // (deselect)
}

// ---- input layer (event thread) -------------------------------------------------------------------------------------
aurora::input::EventResult onEvent(const aurora::input::InputEvent& e, void*) {
    using aurora::input::EventResult;
    using aurora::input::InputEvent;
    using Kind = aurora::input::InputSource::Kind;
    const bool active = cam::active();
    const bool gameKeys = cam::gameKeys();
    const bool walk = s_walkFlag;
    if (e.source.kind == Kind::Keyboard) {
        const auto* k = e.payload.get_if<InputEvent::KeyChanged>();
        if (!k) return active && !gameKeys ? EventResult::Consume : EventResult::Pass;
        const bool ctrl = k->modifiers & SDL_KMOD_CTRL, alt = k->modifiers & SDL_KMOD_ALT;
        const SDL_Scancode s = k->scancode;
        const SDL_Keymod km = SDL_Keymod(k->modifiers);
        using namespace camkeys;
        // a mod window's text field is taking typing: the keys are the field's
        if (active && modui::typing()) return EventResult::Consume;
        const bool press = k->pressed && !k->repeat;
        // a tool's key that shares the toggle key comes first (the level editor's path extrude)
        if (press && active && !gameKeys && !walk && ext::camToolKey(ToolKey{s, km, true})) return EventResult::Consume;
        // the camera on / off (Ctrl+E; in a mission)
        if (press && cam::inMission() && (cam::toggleKey() || cam::enabled()) && pressed(Toggle, s, km)) {
            cam::toggle();
            return EventResult::Consume;
        }
        if (!active || gameKeys) return EventResult::Pass;
        // the port's menu, the overlay and the save states keep their keys
        if (s >= SDL_SCANCODE_F1 && s <= SDL_SCANCODE_F12) return EventResult::Pass;
        // The player's START key opens the pause menu with the camera on too (2026-12-02: no way out of the Mission
        // Creator; his START is Alt). The camera holds the keyboard, so the press goes to the game as a scripted START
        // (startPulse, read by input.cpp poll). A modifier key (Alt + drag orbits) counts on its release, and only
        // when no mouse button was pressed while it was down.
        if (!k->repeat && !walk && !cam::toolMoving() && isStartKey(s)) {
            if (!isModifierKey(s)) {
                if (k->pressed) s_startPulse = kStartPulsePolls;
                return EventResult::Consume;
            }
            std::lock_guard lk(s_mu);
            if (k->pressed) s_startArmed = true;
            else if (s_startArmed) s_startArmed = false, s_startPulse = kStartPulsePolls;
            // (no Consume: the modifier stays the camera's for Alt + drag)
        }
        if (!press) return EventResult::Consume;
        if (walk) {  // flying: only these, the rest is movement (read in the controller)
            if (s == SDL_SCANCODE_ESCAPE) endWalk(false);
            else if (pressed(FreeCam, s, km)) endWalk(true);
            else if (pressed(PauseWorld, s, km)) togglePause();  // (Space while flying too)
            else if (s == SDL_SCANCODE_RETURN || s == SDL_SCANCODE_KP_ENTER) endWalk(true);
            return EventResult::Consume;
        }
        if (ext::camToolKey(ToolKey{s, km, false})) return EventResult::Consume;
        int n = 0;
        if (pressed(FreeCam, s, km)) startWalk();
        else if (pressed(Panel, s, km)) s_panel = !s_panel;
        else if (pressed(FrameCraft, s, km)) cam::frameSelected();
        else if (pressed(TopView, s, km)) cam::topView();
        else if (pressed(MapCenter, s, km)) cam::mapCenter();
        else if (pressed(GameCam, s, km)) cam::home();
        else if (pressed(PauseWorld, s, km)) togglePause();
        else if (pressed(SmoothDown, s, km)) stepSmoothing(-1);
        else if (pressed(SmoothUp, s, km)) stepSmoothing(1);
        else if (s == SDL_SCANCODE_ESCAPE) escape();
        else if (isNum(s, n) && !alt) {
            if (n == 5) gfx::toast(lang::text("FREECAM_TOAST_NO_ORTHO"));
            else if (n != 0) numpadView(n, ctrl);
        }
        return EventResult::Consume;
    }
    if (e.source.kind != Kind::Mouse || !active) return EventResult::Pass;
    if (const auto* w = e.payload.get_if<InputEvent::Scroll>()) {
        const int notch = w->delta.y < 0.f ? 1 : w->delta.y > 0.f ? -1 : 0;  // (delta: positive down; up = zoom in)
        ToolMouse tm;
        tm.wheel = true, tm.notch = notch, tm.mods = SDL_Keymod(w->modifiers);
        if (!walk && ext::camToolMouse(tm)) return EventResult::Consume;
        if (w->modifiers & SDL_KMOD_CTRL) return EventResult::Consume;  // (Ctrl + wheel is the tools')
        const double turned = std::clamp(-double(w->delta.y), -1.0, 1.0);
        if (!walk && cam::wheelOnMark(turned)) return EventResult::Consume;  // (a card that takes the wheel: Lua's)
        std::lock_guard lk(s_mu);
        s_wheel += turned;
        return EventResult::Consume;
    }
    const auto* p = e.payload.get_if<InputEvent::PointerChanged>();
    if (!p) return EventResult::Consume;
    using Phase = InputEvent::PointerChanged::Phase;
    {
        std::lock_guard lk(s_mu);
        if (p->phase == Phase::Down) s_startArmed = false;  // (Alt + drag: not a START)
        if (SDL_Window* win = SDL_GetMouseFocus()) {
            int w = 0, h = 0;
            SDL_GetWindowSize(win, &w, &h);
            if (h > 0) s_winH = float(h);
            if (w > 0) s_winW = float(w);
        }
        if (walk && p->phase == Phase::Move) s_lookDx += p->delta.x, s_lookDy += p->delta.y;
    }
    if (walk) {
        if (p->phase == Phase::Down && p->button == SDL_BUTTON_LEFT) endWalk(true);
        else if (p->phase == Phase::Down && p->button == SDL_BUTTON_RIGHT) endWalk(false);
        return EventResult::Consume;
    }
    const bool alt = p->modifiers & SDL_KMOD_ALT;
    {
        std::lock_guard lk(s_mu);
        s_mouseX = p->position.x, s_mouseY = p->position.y;
    }
    if (p->phase == Phase::Up && p->button == SDL_BUTTON_LEFT) s_leftHeld = false, claimPointer();
    if (p->phase == Phase::Down) {  // a tool first (moving an object: left keeps, right puts it back)
        ToolMouse tm;
        tm.button = p->button, tm.mods = SDL_Keymod(p->modifiers), tm.x = p->position.x, tm.y = p->position.y;
        if (ext::camToolMouse(tm)) return EventResult::Consume;
    }
    std::lock_guard lk(s_mu);
    if (p->phase == Phase::Down && (p->button == SDL_BUTTON_RIGHT || p->button == SDL_BUTTON_LEFT) && !alt) {
        s_click = true;  // (the tools' pick and camera.clicks: draw)
        s_clickRight = p->button == SDL_BUTTON_RIGHT;
        s_clickX = p->position.x, s_clickY = p->position.y;
        if (!s_clickRight) s_leftHeld = true;
    } else if (p->phase == Phase::Down && (p->button == SDL_BUTTON_MIDDLE || (p->button == SDL_BUTTON_LEFT && alt))) {
        s_drag = (p->modifiers & SDL_KMOD_SHIFT) ? Drag::Pan : (p->modifiers & SDL_KMOD_CTRL) ? Drag::Zoom : Drag::Orbit;
        s_dragFlag = true;
    } else if (p->phase == Phase::Up || p->phase == Phase::Cancel) {
        if (p->phase == Phase::Cancel || p->button == SDL_BUTTON_MIDDLE || p->button == SDL_BUTTON_LEFT) {
            s_drag = Drag::None;
            s_dragFlag = false;
        }
    } else if (p->phase == Phase::Move && s_drag != Drag::None) {
        s_dragDx += p->delta.x, s_dragDy += p->delta.y;
    }
    claimPointer();
    return EventResult::Consume;
}
bool captures(const aurora::input::InputSource& src, void*) {
    using Kind = aurora::input::InputSource::Kind;
    return cam::active() && ((src.kind == Kind::Keyboard && !cam::gameKeys()) || src.kind == Kind::Mouse);
}
aurora::input::PointerMode pointer(void*) {
    using aurora::input::PointerMode;
    if (!cam::active()) return PointerMode::None;
    return s_walkFlag || s_dragFlag ? PointerMode::Relative : PointerMode::Visible;
}

// ---- the controller (game thread, from the camera API's frame while it is in charge) -------------------------------
void control(double real, u32 craft) {
    if (const u32 sess = cam::session(); sess != s_session) {  // (turned on again: start afresh)
        s_session = sess;
        {
            std::lock_guard lk(s_mu);
            s_walk = false;
            s_drag = Drag::None;
            s_dragDx = s_dragDy = s_lookDx = s_lookDy = s_wheel = 0;
        }
        s_walkFlag = s_dragFlag = s_leftHeld = false;
        if (s_panelBeforeWalk.exchange(false)) s_panel = true;
        claimPointer();
        using namespace camkeys;
        gfx::toast(lang::text("FREECAM_TOAST_ON", {labelUpper(FreeCam), labelUpper(Panel), labelUpper(Toggle)}));
    }
    (void)craft;
    if (cam::orbiting() && s_walkFlag) endWalk(true);  // (orbit mode: no flying)
    const double dt = std::clamp(real, 0.0, 0.1);
    double dx, dy, lx, ly, wheel;
    Drag drag;
    bool walk;
    {
        std::lock_guard lk(s_mu);
        dx = s_dragDx, dy = s_dragDy, lx = s_lookDx, ly = s_lookDy, wheel = s_wheel, drag = s_drag, walk = s_walk;
        s_dragDx = s_dragDy = s_lookDx = s_lookDy = s_wheel = 0;
        if (wheel && walk) s_walkSpeed = std::clamp(s_walkSpeed * std::pow(1.25, wheel), 2.0, 20000.0);
    }
    if (std::abs(dx) > kWildPx || std::abs(dy) > kWildPx) {
        logf("freecam", "drag: the pointer jumped (%.0f, %.0f) px in one frame: dropped", dx, dy);
        dx = dy = 0;
    }
    if (cam::orbiting()) {  // orbit mode: every drag turns round the point (no pan), Ctrl + drag and the wheel zoom
        if (drag == Drag::Zoom) cam::orbitMove(0, 0, std::exp(dy * 0.004));
        else cam::orbitMove(-dx * kOrbitRadPerPixel, -dy * kOrbitRadPerPixel, 1.0);
        if (wheel) cam::orbitMove(0, 0, std::pow(0.85, wheel));
        return;
    }
    if (walk) {
        const bool* ks = SDL_GetKeyboardState(nullptr);
        using namespace camkeys;
        V3 dir;  // (camera axes: x right, y world up, z forward)
        if (held(FlyForward, ks)) dir.z += 1;
        if (held(FlyBack, ks)) dir.z -= 1;
        if (held(FlyRight, ks)) dir.x += 1;
        if (held(FlyLeft, ks)) dir.x -= 1;
        if (held(FlyUp, ks)) dir.y += 1;
        if (held(FlyDown, ks)) dir.y -= 1;
        if (modui::typing()) dir = V3{};  // (the keys are a text field's)
        const double k = held(FlySlower, ks) ? 0.2 : held(FlyFaster, ks) ? 4.0 : 1.0;
        double speed;
        {
            std::lock_guard lk(s_mu);
            speed = s_walkSpeed;
        }
        cam::navigate(0, [&](Cam& c) {
            c.yaw = cam::wrapAngle(c.yaw - lx * kLookRadPerPixel);
            c.pitch = std::clamp(c.pitch - ly * kLookRadPerPixel, -kMaxPitch, kMaxPitch);
            const cam::Axes a = cam::axes(c);
            const V3 move = a.back * -dir.z + a.right * dir.x + V3{0, dir.y, 0};
            if (cam::dot(move, move) > 0) c.eye = c.eye + cam::norm(move) * (speed * k * dt);
        });
        return;
    }
    if (cam::lockedObject()) {  // camera lock: the drags and the wheel circle / zoom around the object
        const double d0 = cam::lockDistance();
        if (drag == Drag::Orbit || drag == Drag::None) cam::lockMove(-dx * kOrbitRadPerPixel, -dy * kOrbitRadPerPixel, 0);
        else if (drag == Drag::Zoom) cam::lockMove(0, 0, dy * 0.02 * zoomStep(d0));
        if (wheel) cam::lockMove(0, 0, -zoomStep(cam::lockDistance()) * wheel);
        return;
    }
    const u32 sel = cam::selected();
    V3 selCentre;
    double selRadius = 0;
    const bool selBound = sel && cam::objBound(sel, cam::objPos(sel), selCentre, selRadius) && cam::finiteV(selCentre);
    if (dx != 0 || dy != 0) {
        // (an object selected: the middle-button orbit circles it)
        V3 around = sel ? cam::objPos(sel) : V3{};
        const bool onSel = drag == Drag::Orbit && sel && cam::finiteV(around);
        if (onSel && selBound) around = selCentre;
        if (onSel) {  // (a B-wing folded: round its body, model_nodes.h)
            const V3 look = cam::lookPos(sel);
            if (cam::len(look - cam::objPos(sel)) > 0.5) around = look;
        }
        const double fovGame = cam::gameFov();
        float winH;
        {
            std::lock_guard lk(s_mu);
            winH = s_winH;
        }
        cam::navigate(cam::kLeaveLook, [&](Cam& c) {
            if (onSel) {
                orbitAround(c, around, -dx * kOrbitRadPerPixel, -dy * kOrbitRadPerPixel);
                c.dist = std::max(kMinOrbitDist, cam::dot(around - c.eye, cam::forward(c.yaw, c.pitch)));  // (zoom goes toward it)
            } else if (drag == Drag::Orbit || drag == Drag::None) {
                // nothing selected: round a point just in front of the camera
                const V3 near = c.eye + cam::forward(c.yaw, c.pitch) * std::min(c.dist, kFreeOrbitDist);
                orbitAround(c, near, -dx * kOrbitRadPerPixel, -dy * kOrbitRadPerPixel);
            } else if (drag == Drag::Pan) {
                const double fov = (c.fov > 0 ? c.fov : fovGame) * kDeg;
                // (worked out at the orbit point's distance, never under the free orbit point's)
                const double perPixel =
                    s_panSpeed * 2.0 * std::clamp(c.dist, kFreeOrbitDist, kMaxPanDist) * std::tan(fov * 0.5) / std::max(100.0, double(winH));
                const cam::Axes a = cam::axes(c);
                c.eye = c.eye - a.right * (dx * perPixel) + a.up * (dy * perPixel);
            } else {
                zoom(c, -dy * 0.02, zoomStep(c.dist));
            }
        });
    }
    if (wheel) {
        cam::navigate(cam::kLeaveLook, [&](Cam& c) {
            double dist = c.dist;  // (an object selected: the distance to its near side)
            if (selBound) dist = std::max(1.0, cam::len(selCentre - c.eye) - selRadius);
            zoom(c, wheel, zoomStep(dist));
        });
    }
}

const ext::Registrar reg([] { ext::camInput.add(control); });

// ---- drawing (render thread) ----------------------------------------------------------------------------------------
// where the panels on the right start: under a mod toolbar at the top (the level editor's), else near the top
float panelTop(float ui) { return std::max(40.f * ui, modui::topToolbarBottom() + 8.f * ui); }
// a row: its label on the left, the control filling the rest
void labelled(const char* label, float labelW) {
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    ImGui::SameLine(labelW);
    ImGui::SetNextItemWidth(-1.f);
}
// buttons sharing a row in equal widths; the key goes in the tooltip
float shareWidth(int n) {
    const float sp = ImGui::GetStyle().ItemSpacing.x;
    return (ImGui::GetContentRegionAvail().x - sp * float(n - 1)) / float(n);
}
bool keyButton(const std::string& text, const char* id, int key, float w) {
    const bool hit = ImGui::Button((text + "##" + id).c_str(), ImVec2(w, 0.f));
    if (key >= 0 && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", withKey(text, key).c_str());
    return hit;
}

void drawPanel(const Cam& shown, float ui) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowPos(ImVec2(size.x - 12.f * ui, panelTop(ui)), ImGuiCond_Always, ImVec2(1.f, 0.f));
    ImGui::SetNextWindowSize(ImVec2(340.f * ui, 0.f), ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.8f);
    constexpr ImGuiWindowFlags kFlags = ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                                        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing;
    if (ImGui::Begin((withKey(lang::text("FREECAM_PANEL_TITLE"), camkeys::Panel) + "##freecam").c_str(), nullptr, kFlags)) {
        const bool walk = s_walkFlag;
        ImGui::TextUnformatted(
            lang::text(walk ? "FREECAM_PANEL_FLY" : cam::lookingThrough() ? "FREECAM_LOOKING_THROUGH" : "FREECAM_ORBIT").c_str());
        ImGui::TextDisabled("%.0f, %.0f, %.0f", shown.eye.x, shown.eye.y, shown.eye.z);
        ImGui::Separator();
        bool paused = cam::pauseWorld();
        const std::string pausedText = lang::text("FREECAM_PANEL_WORLD_PAUSED");
        if (ImGui::Checkbox((pausedText + "##paused").c_str(), &paused)) cam::setWorldPaused(paused);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", withKey(pausedText, camkeys::PauseWorld).c_str());
        const bool haveCraft = cam::playerCraft() != 0;  // (a parked player craft: a mission; a level in edit mode has none)
        if (haveCraft) {
            bool freeze = cam::freezePlayer(), hide = cam::hidePlayer();
            if (ImGui::Checkbox((lang::text("FREECAM_PANEL_FREEZE_PLAYER") + "##freeze").c_str(), &freeze)) cam::setFreezePlayer(freeze);
            ImGui::SameLine();
            if (ImGui::Checkbox((lang::text("FREECAM_PANEL_HIDE_PLAYER") + "##hide").c_str(), &hide)) cam::setHidePlayer(hide);
        }
        const std::string rowSmooth = lang::text("FREECAM_PANEL_SMOOTHING"), rowZoomSpeed = lang::text("FREECAM_PANEL_ZOOM_SPEED"),
                          rowZoomStep = lang::text("FREECAM_PANEL_ZOOM_STEP"), rowPan = lang::text("FREECAM_PANEL_PAN_SPEED"),
                          rowFly = lang::text("FREECAM_PANEL_FLY_SPEED");
        float labelW = 0.f;
        for (const std::string* t : {&rowSmooth, &rowZoomSpeed, &rowZoomStep, &rowPan, &rowFly})
            labelW = std::max(labelW, ImGui::CalcTextSize(t->c_str()).x);
        labelW += ImGui::GetStyle().ItemSpacing.x * 2.f;
        float smooth = float(cam::smoothing()), zpart, zstep, pan, speed;
        {
            std::lock_guard lk(s_mu);
            speed = float(s_walkSpeed), zstep = float(s_zoomStep), zpart = float(s_zoomPart * 100.0), pan = float(s_panSpeed);
        }
        // (the sliders' formats: the number's printf part goes into the text as %1)
        labelled(rowSmooth.c_str(), labelW);
        if (ImGui::SliderFloat("##smooth", &smooth, 0.f, 2.f, lang::text("FREECAM_FMT_SECONDS", {"%.2f"}).c_str())) cam::setSmoothing(smooth);
        labelled(rowZoomSpeed.c_str(), labelW);
        const bool c1 = ImGui::SliderFloat("##zpart", &zpart, 1.f, 30.f, lang::text("FREECAM_FMT_A_NOTCH", {"%.0f%%"}).c_str(),
                                           ImGuiSliderFlags_Logarithmic);
        labelled(rowZoomStep.c_str(), labelW);
        const bool c2 = ImGui::SliderFloat("##zstep", &zstep, 0.5f, 500.f, lang::text("FREECAM_FMT_A_NOTCH", {"%.0f"}).c_str(),
                                           ImGuiSliderFlags_Logarithmic);
        labelled(rowPan.c_str(), labelW);
        const bool c3 = ImGui::SliderFloat("##pan", &pan, 0.05f, 6.f, "x%.2f", ImGuiSliderFlags_Logarithmic);
        labelled(rowFly.c_str(), labelW);
        const bool c4 = ImGui::SliderFloat("##walk", &speed, 2.f, 5000.f, lang::text("FREECAM_FMT_PER_SECOND", {"%.0f"}).c_str(),
                                           ImGuiSliderFlags_Logarithmic);
        if (c1 || c2 || c3 || c4) {
            std::lock_guard lk(s_mu);
            s_zoomPart = zpart / 100.0, s_zoomStep = zstep, s_panSpeed = pan, s_walkSpeed = speed;
        }
        ImGui::Separator();
        const float w = shareWidth(2);
        if (keyButton(lang::text(walk ? "FREECAM_PANEL_KEEP_SPOT" : "FREECAM_PANEL_FLY_BUTTON"), "fly", camkeys::FreeCam, w))
            walk ? endWalk(true) : startWalk();
        ImGui::SameLine();
        if (keyButton(lang::text("FREECAM_PANEL_TOP_VIEW"), "top", camkeys::TopView, w)) cam::topView();
        if (keyButton(lang::text("FREECAM_PANEL_MAP_MIDDLE"), "middle", camkeys::MapCenter, w)) cam::mapCenter();
        ImGui::SameLine();
        if (keyButton(lang::text("FREECAM_PANEL_FRAME_SELECTED"), "framesel", -1, w)) cam::frameSelected();
        if (haveCraft) {
            if (keyButton(lang::text("FREECAM_PANEL_FRAME_CRAFT"), "framecraft", camkeys::FrameCraft, w)) cam::frame(0);
            ImGui::SameLine();
            if (keyButton(lang::text("FREECAM_PANEL_GAME_CAM"), "gamecam", camkeys::GameCam, w)) cam::home();
        }
        ImGui::Separator();
        if (ImGui::CollapsingHeader((lang::text("FREECAM_PANEL_KEYS") + "##keys").c_str())) {
            ImGui::TextWrapped("%s", lang::text("FREECAM_PANEL_KEYS_HELP").c_str());
            ImGui::Separator();
            for (int a = 0; a < camkeys::count(); a++) {
                ImGui::TextUnformatted(camkeys::label(a).c_str());
                ImGui::SameLine(130.f * ui);
                ImGui::TextDisabled("%s", camkeys::description(a));
            }
            ImGui::TextDisabled("%s", lang::text("FREECAM_PANEL_KEYS_WHERE").c_str());
        }
        ext::camPanelRows();  // (a tool's rows)
        const ImVec2 wp = ImGui::GetWindowPos(), ws = ImGui::GetWindowSize();
        std::lock_guard lk(s_mu);
        s_panelRect[0] = wp.x, s_panelRect[1] = wp.y, s_panelRect[2] = wp.x + ws.x, s_panelRect[3] = wp.y + ws.y;
        s_panelBottom = wp.y + ws.y;
    }
    ImGui::End();
}

// the height grid: level lines round the spot the view looks at, at the grid's height, every 10th brighter, fading
// out to the edge; spaced wider the farther that spot is. Each line in short pieces, cut at the near plane
void drawGrid(ImDrawList* world, const cam::View& v, float ui) {
    double gridY;
    if (!cam::grid(gridY)) return;
    const double over = std::abs(v.eye.y - gridY);
    if (over >= 60000.0) return;
    V3 mid = v.eye;  // (where the view meets the grid, else under the camera)
    if (std::abs(v.fwd.y) > 1e-4)
        if (const double t = (gridY - v.eye.y) / v.fwd.y; t > 0.0 && t < 30000.0) mid = v.eye + v.fwd * t;
    const double spotDist = cam::len(mid - v.eye) + over * 0.25;
    const double step = spotDist < 1500.0 ? 100.0 : spotDist < 8000.0 ? 500.0 : 2500.0;
    constexpr int kHalf = 30;
    const long long ix = std::llround(mid.x / step), iz = std::llround(mid.z / step);
    for (int along = 0; along < 2; along++)
        for (int i = -kHalf; i <= kHalf; i++) {
            const bool major = ((along == 0 ? ix : iz) + i) % 10 == 0;
            for (int j = -kHalf; j < kHalf; j++) {
                auto at = [&](int k) {
                    return along == 0 ? V3{double(ix + i) * step, gridY, double(iz + k) * step} : V3{double(ix + k) * step, gridY, double(iz + i) * step};
                };
                V3 p0 = at(j), p1 = at(j + 1);
                double z0 = v.depth(p0), z1 = v.depth(p1);
                if (z0 < 1.0 && z1 < 1.0) continue;
                if (z0 < 1.0) p0 = p0 + (p1 - p0) * ((1.0 - z0) / (z1 - z0)), z0 = 1.0;
                else if (z1 < 1.0) p1 = p0 + (p1 - p0) * ((1.0 - z0) / (z1 - z0)), z1 = 1.0;
                const double edge = std::max(std::abs(double(i)), std::abs(j + 0.5)) / kHalf;  // 0 middle .. 1 edge
                const int alpha = int((major ? 240.0 : 150.0) * std::clamp((1.0 - edge) * 3.0, 0.0, 1.0));
                if (alpha < 4) continue;
                ImVec2 a, b;
                v.screen(p0, a.x, a.y);
                v.screen(p1, b.x, b.y);
                world->AddLine(a, b, IM_COL32(80, 165, 255, alpha), (major ? 2.f : 1.2f) * ui);
            }
        }
}

// dots along a -> b, the part of it on the screen only (a line cut near the eye ends far outside it)
void drawDots(ImDrawList* world, ImVec2 a, ImVec2 b, ImU32 color, float r, float ui) {
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const double dx = double(b.x) - a.x, dy = double(b.y) - a.y, len = std::hypot(dx, dy), step = 11.0 * ui;
    double t0 = 0, t1 = 1;
    auto cut = [&](double p, double d, double lo, double hi) {
        if (std::abs(d) < 1e-6) return p >= lo && p <= hi;
        const double u = (lo - p) / d, w = (hi - p) / d;
        t0 = std::max(t0, std::min(u, w)), t1 = std::min(t1, std::max(u, w));
        return t0 <= t1;
    };
    if (!(len > 1.0) || !cut(a.x, dx, 0, size.x) || !cut(a.y, dy, 0, size.y)) return;
    for (double d = std::ceil(t0 * len / step) * step; d <= t1 * len; d += step)
        world->AddCircleFilled(ImVec2(float(a.x + dx * d / len), float(a.y + dy * d / len)), r, color);
}

// Lua's marks (camera.marks): lines cut at the near plane, dots, labels. Returns the key of the keyed card under
// (mx, my) (mx < 0: none), the last drawn one (on top), and whether it takes the mouse wheel
std::string drawMarks(ImDrawList* world, const cam::View& v, float ui, float mx, float my, bool& wheel) {
    std::string hover, hint;
    ImVec2 hoverAt;  // (the hovered card's top middle)
    ImU32 hoverColor = 0;
    wheel = false;
    for (const cam::Mark& m : cam::marks()) {
        V3 p0{m.a[0], m.a[1], m.a[2]};
        const float w = std::clamp(m.size, 0.2f, 20.f) * ui;
        if (m.line) {
            V3 p1{m.b[0], m.b[1], m.b[2]};
            const double z0 = v.depth(p0), z1 = v.depth(p1);
            if (z0 < 1.0 && z1 < 1.0) continue;
            if (z0 < 1.0) p0 = p0 + (p1 - p0) * ((1.0 - z0) / (z1 - z0));
            else if (z1 < 1.0) p1 = p0 + (p1 - p0) * ((1.0 - z0) / (z1 - z0));
            ImVec2 a, b;
            v.screen(p0, a.x, a.y);
            v.screen(p1, b.x, b.y);
            if (m.dotted) drawDots(world, a, b, m.color, w * 1.8f, ui);
            else world->AddLine(a, b, m.color, w);
            continue;
        }
        if (m.ring > 0) {  // (a flat circle around the point, on its height: 64 pieces, the ones behind the eye left out)
            constexpr int kN = 64;
            ImVec2 prev;
            bool prevOk = false;
            for (int k = 0; k <= kN; k++) {
                const double a = 6.283185307179586 * double(k % kN) / kN;
                const V3 q{p0.x + std::cos(a) * m.ring, p0.y, p0.z + std::sin(a) * m.ring};
                ImVec2 s;
                const bool ok = v.depth(q) > 1.0;
                if (ok) v.screen(q, s.x, s.y);
                if (ok && prevOk) world->AddLine(prev, s, m.color, w * 2.f);
                prev = s, prevOk = ok;
            }
            ImVec2 sp;
            if (v.project(p0, sp.x, sp.y)) world->AddCircleFilled(sp, 3.f * ui, m.color);
            continue;
        }
        ImVec2 sp;
        if (!v.project(p0, sp.x, sp.y)) continue;
        if (!m.card.empty()) {  // (an objective card standing on the point, a short stem down to it; 2026-12-19)
            // (72 tall: 2026-12-20: "about 2x bigger", now they show only over the unit under the pointer / selected;
            // was 36, 30 before that; cards over one unit side by side in a row centred on it)
            const float ch = 72.f * w, cw = cardicon::widthFor(ch), gap = 4.f * ui;
            const float dx = (float(m.slot) - float(m.slots - 1) * 0.5f) * (cw + gap);
            const ImVec2 c0(sp.x + dx - cw * 0.5f + m.dx * ui, sp.y - ch - 8.f * ui + m.dy * ui);
            if (m.slot == 0 && m.stem) world->AddLine(ImVec2(sp.x, sp.y - 8.f * ui), sp, m.color, 1.5f * ui);
            const bool over = !m.key.empty() && mx >= 0 && mx >= c0.x && mx <= c0.x + cw && my >= c0.y && my <= c0.y + ch;
            if (over) hover = m.key, wheel = m.wheel, hint = m.hint, hoverAt = ImVec2(c0.x + cw * 0.5f, c0.y), hoverColor = m.color;
            gfx::drawCard(world, c0.x, c0.y, ch, m.card, m.image, m.color, m.caption, over, m.dots);
            if (over) world->AddRect(ImVec2(c0.x - 2.f * ui, c0.y - 2.f * ui), ImVec2(c0.x + cw + 2.f * ui, c0.y + ch + 2.f * ui),
                                     IM_COL32(255, 255, 255, 200), 4.f * ui, 0, 1.5f * ui);
            if (!m.text.empty()) world->AddText(ImVec2(c0.x + cw + 5.f * ui, c0.y + 2.f * ui), m.color, m.text.c_str());
            continue;
        }
        if (m.pulse) {  // (every 2.5 s two rings go out from it and fade)
            const double now = ImGui::GetTime();
            for (const double late : {0.0, 0.35}) {
                const float k = float(std::fmod(now + 2.5 - late, 2.5) / 1.4);
                if (k < 1.f) world->AddCircle(sp, (7.f + 27.f * k) * w, (m.color & 0x00FFFFFFu) | (ImU32(230.f * (1.f - k)) << IM_COL32_A_SHIFT), 0, 2.f * ui);
            }
            world->AddCircleFilled(sp, 11.f * w, (m.color & 0x00FFFFFFu) | (ImU32(60) << IM_COL32_A_SHIFT));
        }
        world->AddCircleFilled(sp, w * 4.f, m.color);
        world->AddCircle(sp, w * 4.f + 1.5f * ui, IM_COL32(0, 0, 0, 160), 0, 1.5f * ui);
        if (!m.text.empty()) world->AddText(ImVec2(sp.x + w * 4.f + 6.f * ui, sp.y - 7.f * ui), m.color, m.text.c_str());
    }
    if (!hint.empty()) {  // (over every card)
        const ImVec2 ts = ImGui::CalcTextSize(hint.c_str());
        const float q = 6.f * ui;
        const ImVec2 b0(hoverAt.x - ts.x * 0.5f - q, hoverAt.y - ts.y - 3.f * q), b1(hoverAt.x + ts.x * 0.5f + q, hoverAt.y - q);
        world->AddRectFilled(b0, b1, IM_COL32(0, 0, 0, 225));
        world->AddRect(b0, b1, hoverColor, 0.f, 0, ui);
        world->AddText(ImVec2(b0.x + q, b0.y + q), IM_COL32(226, 233, 245, 255), hint.c_str());
    }
    return hover;
}

}  // namespace

void init() {
    (void)aurora::input::register_layer({
        .label = "red_two.free_camera",
        .priority = aurora::input::kGameLayerPriority + 12,
        .onEvent = onEvent,
        .capturesSource = captures,
        .pointerMode = pointer,
    });
}

bool walking() { return cam::active() && s_walkFlag; }
bool startPulse() {
    int n = s_startPulse.load();
    while (n > 0 && !s_startPulse.compare_exchange_weak(n, n - 1)) {}
    return n > 0;
}

void draw(ImDrawList* dl, float ui) {
    if (!cam::active() || !dl) return;
    // the markers in the world go on ImGui's background list, under the mod windows and toolbars; the status line and
    // hints stay on dl (the foreground)
    ImDrawList* world = ImGui::GetBackgroundDrawList();
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const Cam shown = cam::shown();
    const cam::View v = cam::viewOf(shown, size.x, size.y);
    drawGrid(world, v, ui);
    // (the pointer for the cards' hover: not over an ImGui window / mod GUI)
    const ImVec2 mp = ImGui::GetIO().MousePos;
    const bool overGui = ImGui::GetIO().WantCaptureMouse || modui::pointerOnTray();
    bool markWheel = false;
    const std::string markHover = drawMarks(world, v, ui, overGui ? -1.f : mp.x, mp.y, markWheel);
    cam::setMarkHover(markHover, markWheel);
    ToolDraw td;
    td.fg = dl, td.world = world, td.ui = ui, td.view = v;
    td.walk = s_walkFlag;
    td.held = s_leftHeld;
    const bool panelShown = s_panel;
    float pr[4];
    {
        std::lock_guard lk(s_mu);
        td.click = s_click, td.right = s_click && s_clickRight;
        s_click = false, s_clickRight = false;
        td.sx = s_winW > 0 ? size.x / s_winW : 1.f, td.sy = s_winH > 0 ? size.y / s_winH : 1.f;
        td.cx = s_clickX * td.sx, td.cy = s_clickY * td.sy, td.mx = s_mouseX * td.sx, td.my = s_mouseY * td.sy;
        std::copy(s_panelRect, s_panelRect + 4, pr);
        td.panelBottom = panelShown ? s_panelBottom : panelTop(ui) - 8.f * ui;
    }
    auto inside = [](const float* r, float x, float y) { return r[2] > r[0] && x >= r[0] && x <= r[2] && y >= r[1] && y <= r[3]; };
    const bool imguiMouse = ImGui::GetIO().WantCaptureMouse || modui::pointerOnTray();
    td.overPanel = (panelShown && inside(pr, td.mx, td.my)) || imguiMouse;
    td.clickOnPanel = (panelShown && inside(pr, td.cx, td.cy)) || imguiMouse;
    {
        // the pointer's ray (world.spawn at_pointer, camera.grid_point): from SDL, not the layer's last move (a mod GUI
        // drag holds the mouse, its moves never reach the layer)
        float px = td.mx / std::max(td.sx, 1e-6f), py = td.my / std::max(td.sy, 1e-6f);
        SDL_GetMouseState(&px, &py);
        cam::setPointerRay(v.eye, v.ray(px * td.sx, py * td.sy));
    }
    // a left or right click on a keyed card (camera.mark_clicked) is Lua's: the tools never see it (no pick, no box
    // select, no right-click menu; 2026-12-20: right too, cards sit on the units' origins and take the click first)
    if (!markHover.empty() && td.click && !td.walk && !td.clickOnPanel) {
        cam::setMarkClick(markHover, td.right);
        if (!td.right) cam::setMarkHeld(markHover);
        td.click = false, td.right = false, td.held = false;
    }
    // (a card held: Lua may drag it, camera.mark_held; the tools don't see the button until it is up)
    if (!s_leftHeld || td.walk) cam::setMarkHeld("");
    else if (!cam::markHeld().empty()) td.held = false;
    ext::camToolDraw(td);  // the tools' markers, picks and moves
    // the clicks Lua counts (camera.clicks): in the world, not on a panel, not a tool's
    if (td.click && !td.walk && !td.clickTaken && !td.clickOnPanel)
        cam::countClick(td.right, size.x > 0 ? td.cx / size.x : 0.f, size.y > 0 ? td.cy / size.y : 0.f);
    // the status line, bottom left
    const std::vector<cam::Pose> shots = cam::shots();
    const int activeShot = cam::activeShot();
    const bool look = cam::lookingThrough(), lock = cam::lockToView(), paused = cam::pauseWorld();
    double walkSpeed;
    {
        std::lock_guard lk(s_mu);
        walkSpeed = s_walkSpeed;
    }
    const std::string shotText = shots.empty() ? lang::text("FREECAM_STATUS_NO_CAMERAS")
                                               : lang::text("FREECAM_STATUS_CAM_N_OF_M", {std::to_string(activeShot), std::to_string(shots.size())});
    const std::string mode = td.walk ? lang::text("FREECAM_STATUS_FLY", {std::to_string(int(walkSpeed))}) : lang::text("FREECAM_ORBIT");
    char fov[32], smooth[32];
    snprintf(fov, sizeof fov, "%.0f", shown.fov > 0 ? shown.fov : cam::gameFov());
    snprintf(smooth, sizeof smooth, "%.2f", cam::smoothing());
    const char* player = cam::freezePlayer() ? (cam::hidePlayer() ? "FREECAM_STATUS_PARKED_HIDDEN" : "FREECAM_STATUS_PARKED") : "FREECAM_STATUS_PLAYER_FLIES";
    const std::string text = lang::text("FREECAM_STATUS", {mode, shotText, look ? "  " + lang::text("FREECAM_LOOKING_THROUGH") : "",
                                                           lock ? "  " + lang::text("FREECAM_STATUS_LOCKED_TO_VIEW") : "", fov, smooth,
                                                           paused ? "  |  " + lang::text("FREECAM_WORLD_PAUSED") : "", "  |  " + lang::text(player)});
    const char* line = text.c_str();
    const ImVec2 ts = ImGui::CalcTextSize(line);
    const ImVec2 pos(12.f * ui, size.y - 12.f * ui - ts.y);
    dl->AddRectFilled(ImVec2(pos.x - 6.f * ui, pos.y - 4.f * ui), ImVec2(pos.x + ts.x + 6.f * ui, pos.y + ts.y + 4.f * ui), IM_COL32(0, 0, 0, 150),
                      3.f * ui);
    dl->AddText(pos, look ? IM_COL32(255, 170, 40, 255) : IM_COL32(255, 255, 255, 235), line);
    // looking through: a thin frame, like Blender's camera view
    if (look) dl->AddRect(ImVec2(2, 2), ImVec2(size.x - 2, size.y - 2), IM_COL32(255, 170, 40, 160), 0.f, 0, 2.f * ui);
    if (panelShown) drawPanel(shown, ui);
}

}  // namespace rt::freecam
