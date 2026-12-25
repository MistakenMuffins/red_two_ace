// Mouse flying: the mouse steers the player's craft in flight (settings mouse_mode).
//
// In flight the stick sets the craft's turn and pitch rate (72 / 58 deg/s at full stick for the
// X-wing; see gyro.cpp for the game's curve, measured there). Two ways to turn the mouse into that:
//
// - Virtual stick (mouse_mode=stick): the mouse moves a cursor around the screen's middle, and the
//   cursor's distance from the middle is the stick's deflection (its rate in proportion, through
//   the inverse of the game's curve, as gyro.cpp does): parked off-centre, the craft keeps turning
//   that way. Full deflection at 300 pixels of mouse travel at 100% sensitivity; the cursor stops
//   at the edge of its circle. Middle click (or leaving flight) centres it.
// - Movement (mouse_mode=move, the smooth mouse stick): mouse movement is a turn rate, given to
//   the game as stick exactly as a controller's stick would be, so it flies like the pad straight
//   up, upside down and in space (1000 pixels a second = the craft's full rate at 100%). The rate
//   rises over ~50 ms and eases back to the middle over ~0.2 s when the mouse slows or stops, like
//   a stick let go, then sits at exactly 0 so the game's auto-level runs (2026-12-05: Mouse
//   aim bugged out climbing / diving; wanted: smooth like the pad). Fast flicks run into the
//   craft's own limit.
// - Mouse aim (mouse_mode=aim, like a mouse in a flight shooter): the mouse moves an aim point in
//   the world (a direction from the camera, 1000 units out), drawn as a crosshair; the craft
//   steers its nose toward it on its own (full rate at 12 degrees off) and the lasers fire at it
//   (hle_LaserAutoAim turns each shot's muzzle matrix toward it, up to 25 degrees, instead of the
//   game's auto-aim). The camera and the craft come from hle_game.cpp each frame (setView).
//   The game rolls a banked craft back to level only while both stick axes read exactly 0
//   (CraftAutoRollCheck? 7FC41BBC / CraftAutoLevelCheck? 7FC419C8), and any frame off 0 stops it:
//   so once the nose is near the aim and the craft is banked, the stick is let go entirely until
//   the craft is level (see aimSteer, "levelling").
//   Steep climbs and dives follow the game's own steering (decoded 2026-12-05, PLAYERcraft*::
//   ControlUpdate? 7FC32440 / MoveUpdate? 7FC36D38): pitch and roll turn the craft about its own
//   axes, but the turn (yaw) goes about the world's vertical, so near straight up / down a turn
//   spins the craft about its nose and moves the nose itself only by cos(elevation); and with
//   both stick axes at exactly 0 and the nose past 60 degrees, CraftAutoLevelCheck? pulls the
//   nose back toward level (about 40 deg/s while climbing). So the sideways error is measured
//   on the sphere (heading error x cos(elevation)), and steeper than aim_steep_from the stick
//   never sits at exactly 0: one unit toward the aim, as a thumb on the pad holds it.
//   Diving steeper than aim_dive_from (60, past the game's yaw cut) chasing an aim point spun the
//   craft (rounds 5-11, 2026-12-05), so there Mouse aim flies like Red Two 1.5's own mouse aiming:
//   the mouse turns the craft directly and the crosshair sits on the nose (aimSteer, "dive").
//
// Either one is added to what the physical stick asks for, then given back to the game as stick
// units past the SDK's clamp (dead zone of 15 in front, an octagon of 72), fractions carried to
// the next retrace. Only while the player's craft flies (playerFlying: not paused, not a
// cutscene), no menu or mod window is open and the controller wasn't used after the mouse
// (input::mouseOverPad): then an Aurora input layer above the game's takes the mouse's movement
// (pointer locked and hidden: PointerMode::Relative). Its buttons are pad bindings like keys
// (F1 > Controls, keyboard and mouse page; by default left = A: lasers, accept, skip; right = B),
// everywhere but the game's own menus, which take clicks themselves.
#include "mouse_flight.h"

#include <aurora/input.hpp>
#include <dolphin/pad.h>
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>

#include "cutscene.h"
#include "game_addrs.h"
#include "mod_ui.h"
#include "settings.h"
#include "ext.h"
#include "tunables.h"

namespace rt::mouse {
namespace {
constexpr int kDeadZone = 15, kStickMax = 72, kStickXY = 40;  // the SDK's ClampRegion (main stick)
constexpr float kDeg = 0.0174532925f;
// tuning values: engine_scripts\mouse_flight.json next to the exe (tunables.h; edit while the game runs)
RT_TUNE(kStickPixels, "mouse_flight", "stick_pixels", 300.f, 50.f, 2000.f, 1.f,
        "virtual stick: mouse travel (pixels) to full deflection at 100% sensitivity");
RT_TUNE(kStickCentre, "mouse_flight", "stick_centre", 0.04f, 0.f, 0.5f, 1.f,
        "virtual stick: dead zone at the middle (fraction of full deflection)");
RT_TUNE(kMovePixelsPerSec, "mouse_flight", "move_pixels_per_sec", 1000.f, 100.f, 10000.f, 1.f,
        "movement mode: mouse speed (pixels a second) for the craft's full turn rate at 100%");
RT_TUNE(kMoveSmoothSec, "mouse_flight", "move_smooth", 0.05f, 0.001f, 1.f, 1.f,
        "movement mode: seconds the turn takes to build up as the mouse speeds up");
RT_TUNE(kMoveReleaseSec, "mouse_flight", "move_release", 0.2f, 0.001f, 2.f, 1.f,
        "movement mode: seconds the turn takes to ease back to the middle as the mouse slows or stops");
RT_TUNE(kMoveZero, "mouse_flight", "move_zero", 0.02f, 0.f, 0.2f, 1.f,
        "movement mode: under this fraction of the full rate the stick is exactly centred (the game auto-levels)");
RT_TUNE(kMoveRedTwo, "mouse_flight", "move_red_two", 1.f, 0.f, 1.f, 1.f,
        "movement mode: 1 = Red Two 1.5's own mouse aiming (0.12 deg per pixel at 100%, two polls averaged), 0 = ours");
RT_TUNE(kAimDiveFrom, "mouse_flight", "aim_dive_from", 60.f, 30.f, 89.f, kDeg,
        "mouse aim: degrees: diving steeper than this the mouse turns the craft directly (Red Two 1.5's mouse aiming), the crosshair on the nose");
RT_TUNE(kAimDiveBack, "mouse_flight", "aim_dive_back", 5.f, 0.f, 30.f, kDeg,
        "mouse aim: degrees: the dive steering lets go again this much shallower than aim_dive_from");
RT_TUNE(kAimRadPerPixel, "mouse_flight", "aim_deg_per_pixel", 0.05f, 0.005f, 1.f, kDeg,
        "mouse aim: degrees the aim moves a pixel at 100% sensitivity");
RT_TUNE(kAimFullErr, "mouse_flight", "aim_full_err", 12.f, 1.f, 90.f, kDeg,
        "mouse aim: degrees: the nose this far from the aim turns at the full rate");
RT_TUNE(kAimMaxFromView, "mouse_flight", "aim_max_from_view", 55.f, 5.f, 89.f, kDeg,
        "mouse aim: degrees: the aim stays this close to the camera's forward");
RT_TUNE(kAimMaxElevation, "mouse_flight", "aim_max_elevation", 85.f, 10.f, 89.9f, kDeg,
        "mouse aim: degrees: the aim's elevation stops short of straight up / down");
RT_TUNE(kAimDeadZone, "mouse_flight", "aim_dead_zone", 0.5f, 0.f, 10.f, kDeg,
        "mouse aim: degrees: the nose this close to the aim lets go of the stick (auto-level)");
RT_TUNE(kAimCameraAlong, "mouse_flight", "aim_camera_along", 50.f, 5.f, 180.f, kDeg,
        "mouse aim: degrees: steers only while the camera looks this close along the nose");
RT_TUNE(kAimDistance, "mouse_flight", "aim_distance", 1000.f, 100.f, 20000.f, 1.f,
        "mouse aim: the aim point is this far from the eye (world units)");
RT_TUNE(kAimHoldFrom, "mouse_flight", "aim_steep_from", 55.f, 0.f, 89.f, kDeg,
        "mouse aim: degrees: the nose steeper than this never gets exactly 0 stick (the game pulls it level past 60)");
RT_TUNE(kGunMaxTurn, "mouse_flight", "gun_max_turn", 25.f, 0.f, 90.f, kDeg,
        "mouse aim: degrees the lasers turn toward the aim at most");
// levelling (the game's auto-roll needs the stick at exactly 0 on both axes, every frame):
RT_TUNE(kLevelBankMin, "mouse_flight", "level_bank_min", 3.f, 0.f, 45.f, kDeg,
        "levelling: degrees: banked more than this with the nose near the aim lets go of the stick");
RT_TUNE(kLevelZone, "mouse_flight", "level_zone", 4.f, 0.f, 45.f, kDeg,
        "levelling: degrees: 'near' = the nose this close to the aim");
RT_TUNE(kLevelBankDone, "mouse_flight", "level_bank_done", 0.5f, 0.f, 45.f, kDeg,
        "levelling: degrees: level again under this bank, the stick follows the aim again");
RT_TUNE(kLevelAimMoved, "mouse_flight", "level_aim_moved", 2.f, 0.f, 45.f, kDeg,
        "levelling: degrees: the player moved the aim this far since letting go: steer again");
RT_TUNE(kLevelBreak, "mouse_flight", "level_break", 12.f, 0.f, 90.f, kDeg,
        "levelling: degrees: the nose drifted this far from the aim while levelling: steer again");
RT_TUNE(kLevelMaxClimb, "mouse_flight", "level_max_climb", 45.f, 0.f, 89.f, kDeg,
        "levelling: degrees: not with the nose steeper than this (the game's auto-roll needs it within 50)");
// smoothing (2026-12-03: "a smoothing motion to level would feel nicer"):
RT_TUNE(kSteerFadeOut, "mouse_flight", "steer_fade_out", 0.15f, 0.01f, 5.f, 1.f,
        "smoothing: seconds the stick eases to 0 before the craft levels");
RT_TUNE(kSteerFadeIn, "mouse_flight", "steer_fade_in", 0.35f, 0.01f, 5.f, 1.f,
        "smoothing: seconds the stick eases back in after levelling");
RT_TUNE(kRollEaseIn, "mouse_flight", "roll_ease_in", 0.45f, 0.01f, 5.f, 1.f,
        "smoothing: seconds the game's roll back eases in (hle CraftAutoRollRate)");

std::mutex s_mu;
float s_dx = 0.f, s_dy = 0.f;  // pixels moved since the last poll (layer -> apply)
bool s_centre = false;                 // middle click: centre the virtual stick
std::atomic<bool> s_middle{false};     // the middle button is down (while flying; mods' hold-to-lock)
std::atomic<bool> s_active{false};     // apply decides, the layer's queries read

// apply (game input) and draw (render) share the cursor
std::atomic<float> s_cursorX{0.f}, s_cursorY{0.f};  // virtual stick, -1..1 (y down)
float s_rate[2] = {};   // movement: smoothed rate fractions
float s_carry[2] = {};  // fractions of a stick unit not sent yet
u64 s_lastTb = 0;

// mouse aim: the camera and craft (setView) and the aim direction, under s_viewMu
std::mutex s_viewMu;
View s_view;
float s_aim[3] = {0.f, 0.f, 1.f};
float s_aimH = 0.f, s_aimE = 0.f;  // the aim's heading (about y) and elevation, radians
float s_noseE = 0.f;               // the nose's elevation at the last aimSteer, radians
void aimVector() {  // s_aim from s_aimH / s_aimE (s_viewMu held)
    s_aim[0] = std::cos(s_aimE) * std::sin(s_aimH);
    s_aim[1] = std::sin(s_aimE);
    s_aim[2] = std::cos(s_aimE) * std::cos(s_aimH);
}
bool s_aimSet = false;  // s_aim follows the mouse (false: start at the craft's nose)
bool s_dive = false;    // steep dive: the mouse turns the craft directly (aimSteer)
bool s_levelling = false;            // the stick is let go so the game levels the craft (aimSteer)
float s_levelH = 0.f, s_levelE = 0.f;  // the aim when that started
float s_steerGain = 1.f;               // the aim's stick, faded out for levelling and back in (apply)
std::atomic<u64> s_levelZeroTb{0};     // when the stick reached 0 for levelling (0: not levelling now)

float dot3(const float* a, const float* b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
bool aimMode() { return settings::get().mouseMode == settings::MouseMode::Aim; }

bool wanted() {
    const settings::Settings& s = settings::get();
    // (input::mouseOverPad: a controller used after the mouse flies alone; Mouse aim held the craft on its
    // aim point against the pad's stick. Moving the mouse takes over again, the aim starting at the nose)
    // (a custom cutscene holds the craft: no cursor, no aim, the aim starts at the nose after it; cutscene.cpp. A REC
    // FLIGHT take is a cutscene the player flies in: the mouse flies as ever)
    return s.mouseMode != settings::MouseMode::Off && input::mouseOverPad() && playerFlying() && !gfx::menuOpen() &&
           !modui::windowOpen() && !ext::pointerTaken() && (!cutscene::playing() || cutscene::recording());
}

// The game's own menus take mouse clicks themselves (hle_game.cpp mouseMenuUpdate: the front end,
// main loop mode 6, and the pause screen, game state 2: a click on a row is A, right click B):
// there the mouse buttons' pad bindings (Controls page; left = A, right = B by default) would press
// A or B a second time, so this layer keeps the clicks from them.
bool gameMenuHasMouse() {
    if (!*regionId()) return false;  // the launcher, before the game runs: no game addresses yet
    return peekGuest32(gaddr::kMainMode) == 6 || peekGuest32(gaddr::kGameState) == 2;
}

aurora::input::EventResult onEvent(const aurora::input::InputEvent& e, void*) {
    using aurora::input::EventResult;
    using aurora::input::InputEvent;
    if (e.source.kind != aurora::input::InputSource::Kind::Mouse) return EventResult::Pass;
    const auto* p = e.payload.get_if<InputEvent::PointerChanged>();
    if (!p) return EventResult::Pass;
    const bool button = p->phase == InputEvent::PointerChanged::Phase::Down || p->phase == InputEvent::PointerChanged::Phase::Up;
    if (!s_active.load(std::memory_order_relaxed)) {
        // (presses only: a release always reaches whoever saw the press)
        if (p->phase == InputEvent::PointerChanged::Phase::Down && gameMenuHasMouse() && !gfx::menuOpen()) return EventResult::Consume;
        return EventResult::Pass;
    }
    // flying: movement steers; the buttons go on to their pad bindings (left = A lasers, right =
    // B secondary by default), except the middle button, which centres the cursor / aim
    std::lock_guard lk(s_mu);
    if (p->phase == InputEvent::PointerChanged::Phase::Move) {
        s_dx += p->delta.x;
        s_dy += p->delta.y;
        return EventResult::Consume;
    }
    if (button && p->button == SDL_BUTTON_MIDDLE) {
        // (it centres the virtual stick only: in Mouse aim it snapped the aim back to the nose, and it is the
        // wingman lock button there, held: mods\wingman_command)
        s_middle = p->phase == InputEvent::PointerChanged::Phase::Down;
        if (p->phase == InputEvent::PointerChanged::Phase::Down && !aimMode()) s_centre = true;
        return EventResult::Consume;
    }
    return EventResult::Pass;
}

// the SDK's ClampStick for the main stick: what the game makes of a raw stick position
void clampStick(int& x, int& y) {
    const int sx = x < 0 ? -1 : 1, sy = y < 0 ? -1 : 1;
    x = std::abs(x) <= kDeadZone ? 0 : std::abs(x) - kDeadZone;
    y = std::abs(y) <= kDeadZone ? 0 : std::abs(y) - kDeadZone;
    if (x == 0 && y == 0) return;
    const int d = y <= x ? kStickXY * x + (kStickMax - kStickXY) * y : kStickXY * y + (kStickMax - kStickXY) * x;
    if (kStickXY * kStickMax < d) {
        x = kStickXY * kStickMax * x / d;
        y = kStickXY * kStickMax * y / d;
    }
    x *= sx;
    y *= sy;
}
s8 unclamp(int v) { return s8(v == 0 ? 0 : v + (v < 0 ? -kDeadZone : kDeadZone)); }
// the craft's turn rate (fraction of its maximum) for a stick fraction s, and back (gyro.cpp)
float response(float s) {
    const float a = std::min(std::fabs(s), 1.f);
    return std::copysign(a <= 0.8f ? a * 0.5f : 0.4f + (a - 0.8f) * 3.f, s);
}
float inverseResponse(float f) {
    const float a = std::min(std::fabs(f), 1.f);
    return std::copysign(a <= 0.4f ? a * 2.f : 0.8f + (a - 0.4f) / 3.f, f);
}

void centre() {
    s_cursorX = 0.f;
    s_cursorY = 0.f;
    s_rate[0] = s_rate[1] = 0.f;
    s_carry[0] = s_carry[1] = 0.f;
    std::lock_guard lk(s_viewMu);
    s_aimSet = false;
    s_dive = false;
    s_levelling = false;
    s_steerGain = 1.f;
    s_levelZeroTb = 0;
}

// Red Two 1.5's mouse aiming (gyro.cpp mouseRate, issues #61 / #79): the craft turns about as far
// as the mouse moved, 0.12 deg per pixel at 100%, this poll's and the last one's rate averaged;
// right = +x, mouse up = nose up (-y). Used by Movement turns (move_red_two) and Mouse aim's dive.
void redTwoRate(float dx, float dy, float sens, float dt, float g[2]) {
    constexpr float kDegPerPx = 0.12f, kCraftRateX = 72.f, kCraftRateY = 58.f;
    const float k = kDegPerPx * sens / dt;
    const float now[2] = {dx * k / kCraftRateX, dy * k / kCraftRateY};
    for (int i = 0; i < 2; i++) {
        g[i] = (now[i] + s_rate[i]) * 0.5f;
        s_rate[i] = now[i];
    }
}

// mouse aim: moves the aim direction by the mouse and gives the stick fractions that turn the
// craft's nose toward it (false: no camera yet)
bool aimSteer(float dx, float dy, float sens, float dt, float g[2]) {
    std::lock_guard lk(s_viewMu);
    const View& v = s_view;
    if (!v.valid) return false;
    const float fwd[3] = {-v.back[0], -v.back[1], -v.back[2]};
    // heading (about the world's vertical, y) and elevation of a direction
    auto heading = [](const float* d) { return std::atan2(d[0], d[2]); };
    auto elevation = [](const float* d) { return std::atan2(d[1], std::hypot(d[0], d[2])); };
    auto wrap = [](float a) {
        while (a > 3.14159265f) a -= 6.2831853f;
        while (a < -3.14159265f) a += 6.2831853f;
        return a;
    };
    const float noseH = heading(v.craftFwd), noseE = elevation(v.craftFwd);
    s_noseE = noseE;
    // The camera does not look along the nose (the fly-in after a mission start or a respawn:
    // control is given while that camera still looks at the craft from the side or the front):
    // the aim stays on the nose and does not steer (else the craft turned around for an aim the
    // fly-in camera had placed behind it; 2026-11-30)
    if (dot3(fwd, v.craftFwd) < std::cos(kAimCameraAlong) || !s_aimSet) {
        s_aimH = noseH, s_aimE = noseE;
        s_aimSet = true;
        s_levelling = false;
        s_dive = false;
        g[0] = g[1] = 0.f;
        aimVector();
        return true;
    }
    // Steep dive (2026-12-05: "we have a perfect looking up, but he has the perfect nose
    // dive"): past the game's yaw cut the sideways stick only rolls, and every way of chasing an aim
    // point from there spun the craft. So steeper than kAimDiveFrom the mouse flies the craft as Red
    // Two 1.5 does, and the aim rides on the nose (lasers straight ahead); shallower again, the aim
    // starts from the nose and is chased as usual.
    if (s_dive ? noseE > -(kAimDiveFrom - kAimDiveBack) : noseE < -kAimDiveFrom) {
        s_dive = !s_dive;
        s_rate[0] = s_rate[1] = 0.f;
    }
    if (s_dive) {
        s_aimH = noseH, s_aimE = noseE;
        s_levelling = false;
        aimVector();
        redTwoRate(dx, dy, sens, dt, g);
        return true;
    }
    // The aim is a heading and an elevation in the world, level whatever the craft's bank: the
    // mouse sideways turns it about the vertical, up / down raises it. (It was moved in the
    // camera's frame, which banks with the craft in a turn: the error then had a sideways part
    // that never went to zero, the stick never came back to the middle and the game's auto-level
    // never ran - the craft stayed tilted after a sharp turn; 2026-11-30.) Which way a
    // growing heading goes on the screen: the camera's right, levelled.
    const float hx = std::cos(s_aimH), hz = -std::sin(s_aimH);  // d(direction)/d(heading)
    const float rightSign = v.right[0] * hx + v.right[2] * hz >= 0.f ? 1.f : -1.f;
    const float k = kAimRadPerPixel * sens;
    s_aimH = wrap(s_aimH + rightSign * dx * k);
    s_aimE = std::clamp(s_aimE - dy * k, -kAimMaxElevation, kAimMaxElevation);
    // kept within kAimMaxFromView of the nose (on the screen)
    const float dh = std::clamp(wrap(s_aimH - noseH), -kAimMaxFromView, kAimMaxFromView);
    s_aimH = wrap(noseH + dh);
    s_aimE = std::clamp(s_aimE, noseE - kAimMaxFromView, noseE + kAimMaxFromView);
    aimVector();
    // the stick: right = +x (the heading error, measured to the right), climb = -y (up = dive);
    // within kAimDeadZone of the nose nothing, so the game's auto-level takes over
    auto shape = [](float err) {
        const float a = std::fabs(err);
        if (a <= kAimDeadZone) return 0.f;
        // (settings mouse_follow: 100% = full rate at kAimFullErr off, 200% at half that)
        const float follow = float(std::clamp(settings::get().mouseFollow, settings::kMouseFollowMin, settings::kMouseFollowMax)) / 100.f;
        const float full = std::max(kAimFullErr / follow, kAimDeadZone * 2.f);
        return std::copysign(std::min(1.f, (a - kAimDeadZone) / (full - kAimDeadZone)), err);
    };
    // Levelling. The game rolls a banked craft back to level only on frames where both stick axes
    // are exactly 0 (CraftAutoRollCheck? 7FC41BBC, CraftAutoLevelCheck? 7FC419C8: one frame off 0
    // and it stops). Steering on each axis down to a half degree, the stick almost never sat at 0
    // on both after a hard turn (the banked craft drifts off the aim, the stick corrects, the bank
    // stays): the craft flew on sideways with the mouse still (2026-12-03). So: banked, with
    // the nose near the aim, the stick is let go on both axes until the craft is level, unless the
    // player moves the aim on or the nose drifts far off it. The lasers still turn to the aim.
    const float c = std::clamp(dot3(s_aim, v.craftFwd), -1.f, 1.f);
    const float off = std::acos(c);  // the nose to the aim
    const float bank = std::asin(std::clamp(std::fabs(v.craftRight[1]), 0.f, 1.f));  // the wing's tilt from level
    if (s_levelling) {
        const float moved = std::hypot(wrap(s_aimH - s_levelH) * std::cos(s_aimE), s_aimE - s_levelE);
        if (bank < kLevelBankDone || moved > kLevelAimMoved || off > kLevelBreak) s_levelling = false;
    } else if (bank > kLevelBankMin && off < kLevelZone && std::fabs(noseE) < kLevelMaxClimb) {
        s_levelling = true;
        s_levelH = s_aimH, s_levelE = s_aimE;
    }
    // (while levelling apply fades the stick out to 0: steer as usual until then)
    // The sideways error as an angle on the sphere: the game turns about the world's vertical,
    // which moves the nose by only cos(elevation) of the turn, so near straight up / down the
    // heading error alone (big, and jumpy where the nose's heading is barely defined) slammed the
    // stick full one way and the other and the craft spun about its nose (2026-12-05)
    g[0] = shape(rightSign * dh * std::cos(noseE));
    g[1] = -shape(s_aimE - noseE);
    return true;
}
}  // namespace

void setView(const View& v) {
    std::lock_guard lk(s_viewMu);
    s_view = v;
}

bool gunTarget(float out[3], float& maxTurn) {
    if (!active() || !aimMode()) return false;
    std::lock_guard lk(s_viewMu);
    if (!s_view.valid || !s_aimSet) return false;
    for (int i = 0; i < 3; i++) out[i] = s_view.eye[i] + s_aim[i] * kAimDistance;
    maxTurn = kGunMaxTurn;
    return true;
}

bool middleHeld() { return active() && s_middle.load(); }

float levelEase() {
    const u64 t0 = s_levelZeroTb.load();
    if (!t0 || !active()) return 1.f;
    const float t = std::clamp(float(double(tbNow() - t0) / double(kTbClock)) / kRollEaseIn, 0.f, 1.f);
    return t * t * (3.f - 2.f * t);  // smoothstep
}

bool view(View& out) {
    std::lock_guard lk(s_viewMu);
    out = s_view;
    return s_view.valid;
}

bool aimRay(float eye[3], float dir[3]) {
    if (!active() || !aimMode()) return false;
    std::lock_guard lk(s_viewMu);
    if (!s_view.valid || !s_aimSet) return false;
    for (int i = 0; i < 3; i++) eye[i] = s_view.eye[i], dir[i] = s_aim[i];
    return true;
}

void init() {
    (void)aurora::input::register_layer({
        .label = "red_two.mouse_flight",
        .priority = aurora::input::kGameLayerPriority + 5,
        .onEvent = onEvent,
        .pointerMode = [](void*) {
            return s_active.load(std::memory_order_relaxed) ? aurora::input::PointerMode::Relative
                                                            : aurora::input::PointerMode::None;
        },
    });
}

bool active() { return s_active.load(std::memory_order_relaxed); }

void apply(PADStatus& st) {
    const settings::Settings& s = settings::get();
    const bool on = wanted();
    float dx, dy;
    bool centreNow;
    {
        std::lock_guard lk(s_mu);
        dx = s_dx, dy = s_dy;
        s_dx = s_dy = 0.f;
        centreNow = s_centre;
        s_centre = false;
    }
    const u64 now = tbNow();
    const float dt = s_lastTb ? std::clamp(float(double(now - s_lastTb) / double(kTbClock)), 0.001f, 0.1f) : 1.f / 60.f;
    s_lastTb = now;
    if (on != s_active.load(std::memory_order_relaxed)) {
        s_active = on;  // (the layer's pointer mode follows: the router asks it every event)
        logf("mouse", "mouse flying %s", on ? "on (pointer captured)" : "off");
        centre();
        return;  // (the first delta after capturing is the jump to the lock point)
    }
    if (!on) {
        s_middle = false;  // (a release while not flying went elsewhere)
        return;
    }
    if (centreNow) centre();
    const float sens = float(std::clamp(s.mouseSensitivity, settings::kMouseSensitivityMin, settings::kMouseSensitivityMax)) / 100.f;
    if (s.mouseInvertY) dy = -dy;
    // the craft's rate the mouse asks for, as a fraction of its maximum: right = +x, and +y = dive:
    // the game's stick flies like a plane's (pushed up = dive), so the cursor below the middle, or
    // the mouse pulled toward you, dives and the other way climbs (mouse_invert_y flips it)
    float g[2];
    if (s.mouseMode == settings::MouseMode::Aim) {
        if (!aimSteer(dx, dy, sens, dt, g)) return;
        // levelling: the stick fades to exactly 0 (the game's roll back starts there, eased in by
        // levelEase) and fades back in after, so neither end of it jerks the craft
        s_steerGain = s_levelling ? std::max(0.f, s_steerGain - dt / kSteerFadeOut) : std::min(1.f, s_steerGain + dt / kSteerFadeIn);
        if (s_levelling && s_steerGain <= 0.f) {
            if (!s_levelZeroTb.load()) s_levelZeroTb = now;
        } else {
            s_levelZeroTb = 0;
        }
        g[0] *= s_steerGain;
        g[1] *= s_steerGain;
        if (g[0] == 0.f && g[1] == 0.f) s_carry[0] = s_carry[1] = 0.f;  // (no stray unit: the game levels only at exactly 0)
    } else if (s.mouseMode == settings::MouseMode::Stick) {
        float cx = s_cursorX + dx * sens / kStickPixels, cy = s_cursorY + dy * sens / kStickPixels;
        const float len = std::hypot(cx, cy);
        if (len > 1.f) cx /= len, cy /= len;
        s_cursorX = cx;
        s_cursorY = cy;
        // the cursor's distance from the middle past a small dead zone, in proportion
        const float m = std::min(1.f, std::hypot(cx, cy));
        const float k = m <= kStickCentre ? 0.f : (m - kStickCentre) / (1.f - kStickCentre) / m;
        g[0] = cx * k;
        g[1] = cy * k;
    } else if (kMoveRedTwo >= 0.5f) {
        redTwoRate(dx, dy, sens, dt, g);
    } else {
        // pixels a second -> rate fraction, smoothed (one retrace's delta jitters with the mouse's
        // rate): quick to build up (or to reverse), slower to ease back like a stick let go, and
        // exactly 0 near the middle (the game levels the craft only with the stick at exactly 0)
        const float want[2] = {dx / dt * sens / kMovePixelsPerSec, dy / dt * sens / kMovePixelsPerSec};
        for (int i = 0; i < 2; i++) {
            const float w = std::clamp(want[i], -1.f, 1.f);
            const bool easing = w * s_rate[i] >= 0.f && std::fabs(w) < std::fabs(s_rate[i]);
            s_rate[i] += (w - s_rate[i]) * std::min(1.f, dt / (easing ? kMoveReleaseSec : kMoveSmoothSec));
            if (std::fabs(s_rate[i]) < kMoveZero && std::fabs(w) < kMoveZero) s_rate[i] = 0.f;
            g[i] = s_rate[i];
        }
        if (g[0] == 0.f && g[1] == 0.f) s_carry[0] = s_carry[1] = 0.f;  // (no stray unit: the game levels only at exactly 0)
    }
    if (st.err != PAD_ERR_NONE) {  // (no controller: the mouse is port 1's stick by itself)
        st = {};
        st.err = PAD_ERR_NONE;
    }
    int phys[2] = {st.stickX, st.stickY};
    clampStick(phys[0], phys[1]);
    int out[2];
    for (int i = 0; i < 2; i++) {
        const float want = std::clamp(response(float(phys[i]) / float(kStickMax)) + g[i], -1.f, 1.f);
        const float total = inverseResponse(want) * float(kStickMax) + s_carry[i];
        out[i] = std::clamp(int(std::lround(total)), -kStickMax, kStickMax);
        s_carry[i] = std::abs(out[i]) < kStickMax ? total - float(out[i]) : 0.f;
    }
    // steep: never exactly 0 on both axes, or CraftAutoLevelCheck? 7FC419C8 pulls the nose back
    // toward level (past 60 degrees) and the stick pulls it up again: the climb jerked. One unit
    // (about half a degree a second) toward the aim's elevation, climbing when on it.
    if (s.mouseMode == settings::MouseMode::Aim && !s_levelling && !s_dive && out[0] == 0 && out[1] == 0) {
        float noseE, aimE;
        {
            std::lock_guard lk(s_viewMu);
            noseE = s_noseE, aimE = s_aimE;
        }
        if (std::fabs(noseE) > kAimHoldFrom) {
            out[1] = aimE < noseE ? 1 : -1;  // (+y dives)
            s_carry[1] = 0.f;
        }
    }
    st.stickX = unclamp(out[0]);
    st.stickY = unclamp(out[1]);
    static const bool log = envFlag("R2_MOUSE_LOG");
    static u32 polls = 0;
    if (log && polls++ % 30 == 0)
        logf("mouse", "%s: rate %.2f, %.2f -> stick %d,%d (physical %d,%d)%s", settings::mouseModeName(s.mouseMode), g[0],
             g[1], out[0], out[1], phys[0], phys[1], s_levelling ? ", levelling" : s_dive ? ", dive" : "");
}

// mouse aim's crosshair: the aim point projected with the flight camera
static void drawAim(ImDrawList* dl, float ui) {
    View v;
    float aim[3];
    {
        std::lock_guard lk(s_viewMu);
        if (!s_view.valid || !s_aimSet) return;
        v = s_view;
        memcpy(aim, s_aim, sizeof aim);
    }
    const ImGuiIO& io = ImGui::GetIO();
    // (the picture the camera's aspect fills, centred in the window: as the debug overlay's labels)
    const float W = io.DisplaySize.x, H = std::max(io.DisplaySize.y, 1.f);
    const float pw = v.aspect > 0.3f ? std::min(W, H * v.aspect) : W, ph = v.aspect > 0.3f ? pw / v.aspect : H;
    // a point given relative to the eye, on the screen (false: behind the camera)
    auto toScreen = [&](const float* d, ImVec2& out) {
        const float c[4] = {dot3(d, v.right), dot3(d, v.up), dot3(d, v.back), 1.f};  // camera space
        float clip[4];
        for (int r = 0; r < 4; r++) clip[r] = v.proj[r * 4] * c[0] + v.proj[r * 4 + 1] * c[1] + v.proj[r * 4 + 2] * c[2] + v.proj[r * 4 + 3];
        if (clip[3] <= 0.f) return false;
        out = ImVec2((W - pw) * 0.5f + (clip[0] / clip[3] * 0.5f + 0.5f) * pw, (H - ph) * 0.5f + (0.5f - clip[1] / clip[3] * 0.5f) * ph);
        return true;
    };
    const ImU32 col = IM_COL32(255, 200, 90, 230), shade = IM_COL32(0, 0, 0, 120);
    // where the nose points (the same distance out, from the craft): a small dot, so the gap the
    // craft is closing shows
    {
        float d[3];
        for (int i = 0; i < 3; i++) d[i] = v.craftPos[i] - v.eye[i] + v.craftFwd[i] * kAimDistance;
        ImVec2 n;
        if (toScreen(d, n)) {
            dl->AddCircleFilled(n, 3.4f * ui, shade, 12);
            dl->AddCircleFilled(n, 2.2f * ui, IM_COL32(255, 200, 90, 170), 12);
        }
    }
    const float d[3] = {aim[0] * kAimDistance, aim[1] * kAimDistance, aim[2] * kAimDistance};
    ImVec2 p;
    if (!toScreen(d, p)) return;
    const float r = 11.f * ui, g = 5.f * ui;
    for (int pass = 0; pass < 2; pass++) {
        const ImU32 c = pass ? col : shade;
        const float w = (pass ? 1.6f : 3.4f) * ui;
        dl->AddCircle(p, r, c, 24, w);
        dl->AddLine(ImVec2(p.x - r - g, p.y), ImVec2(p.x - r + g, p.y), c, w);
        dl->AddLine(ImVec2(p.x + r - g, p.y), ImVec2(p.x + r + g, p.y), c, w);
        dl->AddLine(ImVec2(p.x, p.y - r - g), ImVec2(p.x, p.y - r + g), c, w);
        dl->AddLine(ImVec2(p.x, p.y + r - g), ImVec2(p.x, p.y + r + g), c, w);
    }
}

void draw(ImDrawList* dl, float ui) {
    if (!active()) return;
    if (aimMode()) {
        drawAim(dl, ui);
        return;
    }
    if (settings::get().mouseMode != settings::MouseMode::Stick) return;
    const ImGuiIO& io = ImGui::GetIO();
    const ImVec2 c(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
    const float r = io.DisplaySize.y * 0.22f;  // the cursor's circle (full deflection)
    const ImU32 ring = IM_COL32(255, 170, 60, 50), dead = IM_COL32(255, 170, 60, 90), dot = IM_COL32(255, 200, 90, 220);
    dl->AddCircle(c, r, ring, 64, 1.5f * ui);
    dl->AddCircle(c, r * kStickCentre, dead, 24, 1.5f * ui);
    const ImVec2 p(c.x + s_cursorX.load() * r, c.y + s_cursorY.load() * r);
    const float len = std::hypot(p.x - c.x, p.y - c.y);
    if (len > r * kStickCentre) dl->AddLine(c, p, IM_COL32(255, 170, 60, 70), 1.5f * ui);
    dl->AddCircleFilled(p, 4.f * ui, dot, 16);
    dl->AddCircle(p, 8.f * ui, dot, 20, 1.5f * ui);
}

}  // namespace rt::mouse
