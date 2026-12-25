// Engine control of walkers and turrets: see control.h (and LUA-API.md "Engine control").
#include "control.h"

#include "camera_rig.h"
#include "camera_api.h"
#include "mod_ui.h"
#include "play_mode.h"
#include "settings.h"
#include "ext.h"
#include "walker.h"
#include "world_spawn.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"

#include <aurora/input.hpp>
#include <dolphin/pad.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_scancode.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <string>
#include <tuple>
#include <vector>

namespace rt::control {
namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;
constexpr const char* kRig = "control";  // the camera rig holder
constexpr double kSprint = 1.5;  // B / Shift: x top speed

bool alive(const Entry& e) { return guestPtr(e.obj) && pk32(e.obj + 0x80) == e.vt && !(pk32(e.obj) & 2u); }

std::vector<Entry> s_entries;

// Lua's requests that need the game's registers (taking, releasing), done in frame()
struct Req {
    enum Kind { Take, Release } kind = Take;
    double id = 0;           // a handle or an object address; Release: 0 = every one
    bool all = false;
    Tuning t;
    Source source = Source::Script;
    std::string to;          // Release: "hold" / "ai" / "" (back to what it was)
    std::string camera;      // Take: "chase" / "mount" / "orbit" puts the camera on it once taken
    lua::Callback done;
    int gen = 0;
};
std::vector<Req> s_reqs;

// the camera
struct Cam {
    u32 obj = 0;
    View view = View::None;
    double orbitYaw = 0, orbitPitch = 20, orbitDist = 60;  // orbit: degrees round the object, distance
    double fov = 0;
} s_cam;

// the pad (input thread -> game thread)
std::mutex s_padMutex;
struct Pad {
    double sx = 0, sy = 0, cx = 0, cy = 0;
    bool fire = false, centre = false, fast = false, valid = false;  // fast: B held (sprint)
} s_pad;
double s_rawSx = 0, s_rawSy = 0, s_rawCx = 0, s_rawCy = 0;  // before mouse flying (padBeforeMouse)
bool s_rawValid = false;
bool s_padOwned = false;  // an entry is pad-driven: filterPad takes the controls (written on the game thread)

// mouse look (input thread layer -> game thread)
std::atomic<bool> s_lookOn{false};      // the layer takes the mouse now (game thread decides)
std::atomic<bool> s_mouseFire{false};   // left button held
std::atomic<bool> s_mouseCentre{false}; // middle button pressed
std::atomic<bool> s_shiftHeld{false};   // a Shift key held (read here: the keyboard's B binding didn't reach the pad)
float s_lookDx = 0.f, s_lookDy = 0.f;   // pixels since the game thread last took them (s_padMutex)
int s_gameKeysWas = -1;                 // the free camera's game_keys before we took the keyboard (-1: not taken)

bool lookAllowed() {
    return !gfx::menuOpen() && (!modui::windowOpen() || modui::guiTucked()) && !ext::pointerTaken() && peekGuest32(gaddr::kGameState) != 2;
}

aurora::input::EventResult onLookEvent(const aurora::input::InputEvent& ev, void*) {
    using aurora::input::EventResult;
    using aurora::input::InputEvent;
    if (ev.source.kind == aurora::input::InputSource::Kind::Keyboard) {  // (watched only, never taken)
        if (const auto* k = ev.payload.get_if<InputEvent::KeyChanged>())
            if (k->scancode == SDL_SCANCODE_LSHIFT || k->scancode == SDL_SCANCODE_RSHIFT) s_shiftHeld = k->pressed;
        return EventResult::Pass;
    }
    if (ev.source.kind != aurora::input::InputSource::Kind::Mouse || !s_lookOn.load(std::memory_order_relaxed))
        return EventResult::Pass;
    const auto* p = ev.payload.get_if<InputEvent::PointerChanged>();
    if (!p) return EventResult::Pass;
    using Phase = InputEvent::PointerChanged::Phase;
    if (p->phase == Phase::Move) {
        std::lock_guard lk(s_padMutex);
        s_lookDx += p->delta.x, s_lookDy += p->delta.y;
    } else if (p->button == SDL_BUTTON_LEFT) {
        s_mouseFire = p->phase == Phase::Down;
    } else if (p->button == SDL_BUTTON_MIDDLE && p->phase == Phase::Down) {
        s_mouseCentre = true;
    }
    return EventResult::Consume;
}

// game thread: mouse look on / off, and the free camera's keyboard for the game while it is on
void setLook(bool on) {
    if (s_lookOn.exchange(on) == on) return;
    if (!on) s_mouseFire = false;
    {
        std::lock_guard lk(s_padMutex);
        s_lookDx = s_lookDy = 0.f;
    }
    if (on && s_gameKeysWas < 0) {
        s_gameKeysWas = cam::gameKeys() ? 1 : 0;
        cam::setGameKeys(true);
    } else if (!on && s_gameKeysWas >= 0) {
        cam::setGameKeys(s_gameKeysWas == 1);
        s_gameKeysWas = -1;
    }
    logf("control", "mouse look %s", on ? "on (pointer captured, keyboard to the game)" : "off");
}

double axis(int v) {  // -127..127 -> -1..1 with a small deadzone (the game's sticks are already shaped)
    const double a = std::clamp(double(v) / 110.0, -1.0, 1.0);
    return std::fabs(a) < 0.08 ? 0.0 : a;
}

void tell(Entry& e, const char* why) {
    logf("control", "%08X (object %08X) ends: %s", e.handle, e.obj, why);
    lua::log("control: %08X ends: %s", e.handle, why);
    if (e.onEnd && e.gen == lua::generation()) {
        const lua::Callback cb = e.onEnd;  // (copied: the callback may take it again)
        lua::call(cb, double(e.handle), std::string(why));
    }
}

void dropCamera() {
    if (s_cam.view != View::None) camrig::release(kRig);
    s_cam = {};
}

// gives an entry's object back: held again (a world.spawn object that was held, or "hold") or to the game's AI
void giveBack(Ctx& c, Entry& e, const std::string& to, const char* why) {
    if (alive(e)) {
        if (e.kind == Kind::Walker) walker::released(c, e);
        const bool toHold = to == "hold" || (to.empty() && e.wasHeld);
        if (toHold) {
            const int cls = worldspawn::spawnedClass(e.obj);
            worldspawn::hold(c, e.obj, cls >= 0 ? u32(cls) : 0u);
        }
        // (2026-12-07: a walker DRIVE woke stayed awake in the editor, aiming its head at Rebels and shooting)
        if (e.wasAsleep && playmode::craftless() && !worldspawn::scenePlaying()) worldspawn::setAsleep(e.obj, true);
        logf("control", "%08X back to %s", e.obj, toHold ? "held" : "the game's AI");
    }
    if (s_cam.obj == e.obj) dropCamera();
    tell(e, why);
}

// a handle (world.spawn's, the game's) or an object address -> the object and its handle
bool resolve(Ctx& c, double id, u32& obj, u32& handle) {
    const u32 v = u32(int64_t(id));
    obj = guestCall(c, gfn::HandleToObject, v);
    if (guestPtr(obj) && guestPtr(pk32(obj + 0x80))) return handle = v, true;
    if (guestPtr(v) && guestPtr(pk32(v + 0x80))) {
        obj = v;
        handle = pk32(v + 0x14);  // (the object's own handle, as AiLaserBoltFire's owner)
        return true;
    }
    return false;
}

void take(Ctx& c, Req& q) {
    auto fail = [&](const std::string& why) {
        lua::log("control.take(%08X): %s", u32(int64_t(q.id)), why.c_str());
        if (q.done && q.gen == lua::generation()) lua::call(q.done, q.id, why);
    };
    u32 obj = 0, handle = 0;
    if (!resolve(c, q.id, obj, handle)) return fail("no such object (gone?)");
    if (pk32(obj) & 2u) return fail("it is being destroyed");
    Entry* e = find(obj);
    const bool fresh = !e;
    Entry n;
    if (fresh) {
        n.obj = obj, n.vt = pk32(obj + 0x80), n.handle = handle;
        std::string why;
        if (!walker::accept(c, n, why)) return fail(why.empty() ? "not something control can take yet (walkers: AT-ST, AT-PT)" : why);
        e = &n;
    }
    e->t = q.t;
    if (e->kind == Kind::Walker) walker::tune(*e);  // (class defaults for what the options left out)
    e->source = q.source;
    e->onEnd = q.done;
    e->gen = q.gen;
    if (q.source == Source::Pad)
        for (Entry& o : s_entries)
            if (o.obj != obj && o.source == Source::Pad) o.source = Source::Script, o.in = {};  // (one pad-driven at a time)
    if (fresh) {
        n.wasHeld = worldspawn::held(obj);
        if (n.wasHeld) worldspawn::letGo(obj);  // (its pin and silent guns: control holds it now)
        n.wasAsleep = worldspawn::asleep(obj);
        if (n.wasAsleep) worldspawn::setAsleep(obj, false);  // (frozen in the editor: its update runs again)
        s_entries.push_back(n);
        logf("control", "took %08X (object %08X, vt %08X) from %s: heading %.0f, speed %.1f, %s", handle, obj, n.vt,
             n.wasHeld ? "held" : "the game's AI", n.heading, n.t.maxSpeed, q.source == Source::Pad ? "pad" : "script");
    }
    if (!q.camera.empty()) {
        if (s_cam.view == View::None) camrig::take(kRig);
        s_cam.obj = obj;
        s_cam.view = q.camera == "mount" ? View::Mount : q.camera == "orbit" ? View::Orbit : View::Chase;
        if (Entry* t = find(obj)) t->camYSet = false;
    }
}

void releaseReq(Ctx& c, const Req& q) {
    u32 obj = 0, handle = 0;
    if (!q.all && !resolve(c, q.id, obj, handle)) return;
    for (auto it = s_entries.begin(); it != s_entries.end();)
        if (q.all || it->obj == obj) {
            Entry e = *it;
            it = s_entries.erase(it);
            giveBack(c, e, q.to, "released");
        } else {
            ++it;
        }
}

// the pad's inputs into the pad-driven entry (its head follows the mouse while the C-stick rests)
void padInputs(Entry& e) {
    Pad p;
    {
        std::lock_guard lk(s_padMutex);
        p = s_pad;
    }
    // B (pad) or Shift held: 1.5 x speed (2026-12-06)
    const bool fast = p.fast || s_shiftHeld.load(std::memory_order_relaxed);
    e.in.move = fast ? p.sy * kSprint : p.sy, e.in.turn = p.sx;
    float mdx, mdy;
    {
        std::lock_guard lk(s_padMutex);
        mdx = s_lookDx, mdy = s_lookDy;
        s_lookDx = s_lookDy = 0.f;
    }
    const bool look = s_lookOn.load(std::memory_order_relaxed);
    const bool centre = p.centre || (look && s_mouseCentre.exchange(false));
    e.in.fire = p.fire || (look && s_mouseFire.load(std::memory_order_relaxed));
    e.in.centre = centre;
    if (p.sx != 0 || p.sy != 0) e.walkTo = false;
    if (centre) {
        e.look = Look::Angles, e.wantYaw = 0, e.wantPitch = 0;
    } else if (p.cx != 0 || p.cy != 0) {
        e.look = Look::Input, e.in.lookYaw = p.cx, e.in.lookPitch = p.cy;
    } else if (look && (mdx != 0.f || mdy != 0.f)) {
        // the mouse sets where the head should look (0.12 deg a pixel at 100%, Red Two's mouse rate); stepHead eases
        // the head after it
        const settings::Settings& st = settings::get();
        const double k = 0.12 * e.t.mouseScale *
                         std::clamp(double(st.mouseSensitivity), double(settings::kMouseSensitivityMin),
                                    double(settings::kMouseSensitivityMax)) / 100.0;
        if (e.look != Look::Mouse) e.look = Look::Mouse, e.wantYaw = e.headYaw, e.wantPitch = e.headPitch;
        e.wantYaw = headYawIn(e.t, e.wantYaw - mdx * k);  // (2026-12-06: right was left)
        e.wantPitch = std::clamp(e.wantPitch + (st.mouseInvertY ? mdy : -mdy) * k, -e.t.pitchDown, e.t.pitchUp);
        e.in.lookYaw = e.in.lookPitch = 0;
    } else {
        e.in.lookYaw = e.in.lookPitch = 0;
    }
}

// the camera's pose from the object's mount (right, up, forward, position) and its look
void cameraPose(const Entry& e) {
    double at[3] = {pkf(e.obj + 0xA8), pkf(e.obj + 0xAC) + 14.0, pkf(e.obj + 0xB0)};
    if (e.haveMount) at[0] = e.mount[9], at[1] = e.mount[10], at[2] = e.mount[11];
    const double yaw = e.heading + e.headYaw, pitch = e.headPitch;
    double eye[3] = {at[0], at[1], at[2]}, lookYaw = yaw, lookPitch = pitch;
    if (s_cam.view == View::Chase) {
        // orbits the walker's centre (2026-12-06): behind and along where the head looks, so looking up swings
        // the camera down behind it and the walker stays in frame; never under its feet; looks at the centre
        const double feet = pkf(e.obj + 0xAC);
        const double c[3] = {pkf(e.obj + 0xA8), (e.camYSet ? e.camY : at[1]) + e.t.eye, pkf(e.obj + 0xB0)};
        const double cy = std::cos(pitch * kDeg);
        eye[0] = c[0] - std::sin(yaw * kDeg) * cy * e.t.back;
        eye[1] = std::max(c[1] - std::sin(pitch * kDeg) * e.t.back, feet + 2.0);
        eye[2] = c[2] - std::cos(yaw * kDeg) * cy * e.t.back;
        const double dx = c[0] - eye[0], dy = c[1] - eye[1], dz = c[2] - eye[2];
        lookYaw = std::atan2(dx, dz) / kDeg;
        lookPitch = std::atan2(dy, std::sqrt(dx * dx + dz * dz)) / kDeg;
    } else if (s_cam.view == View::Mount) {
        eye[0] += std::sin(yaw * kDeg) * std::cos(pitch * kDeg) * 2.0;  // (just in front of the node: not inside the head)
        eye[1] += std::sin(pitch * kDeg) * 2.0 + 1.0;
        eye[2] += std::cos(yaw * kDeg) * std::cos(pitch * kDeg) * 2.0;
    } else {  // Orbit: round the head, looking at it
        const double oy = (e.heading + s_cam.orbitYaw) * kDeg, op = s_cam.orbitPitch * kDeg;
        eye[0] += -std::sin(oy) * std::cos(op) * s_cam.orbitDist;
        eye[1] += std::sin(op) * s_cam.orbitDist;
        eye[2] += -std::cos(oy) * std::cos(op) * s_cam.orbitDist;
        lookYaw = e.heading + s_cam.orbitYaw, lookPitch = -s_cam.orbitPitch;
    }
    camrig::setPose(kRig, camrig::fromAngles(eye[0], eye[1], eye[2], lookYaw, lookPitch, s_cam.fov));
}
}  // namespace

u32 guestCall(Ctx& c, void (*fn)(Ctx&), u32 r3, u32 r4, u32 r5, u32 r6, double f1, u32 r7, u32 r8, u32 r9, u32 r10) {
    const Ctx saved = c;
    c.r[1] = (saved.r[1] - 0x200u) & ~0xFu;
    c.lr = 0;
    c.r[3] = r3, c.r[4] = r4, c.r[5] = r5, c.r[6] = r6, c.r[7] = r7, c.r[8] = r8, c.r[9] = r9, c.r[10] = r10;
    c.f[1] = c.ps1[1] = f1;
    fn(c);
    const u32 r = c.r[3];
    c = saved;
    return r;
}

u32 guestCall(Ctx& c, void (*fn)(Ctx&), std::initializer_list<u32> rs, std::initializer_list<double> fs, u32 below) {
    const Ctx saved = c;
    c.r[1] = ((below ? below : saved.r[1]) - 0x200u) & ~0xFu;
    c.lr = 0;
    int i = 3;
    for (const u32 v : rs) c.r[i++] = v;
    i = 1;
    for (const double v : fs) c.f[i] = c.ps1[i] = v, i++;
    fn(c);
    const u32 r = c.r[3];
    c = saved;
    return r;
}

GuestScope::GuestScope(Ctx& ctx, u32 frame) : c(ctx), sp(ctx.r[1]), lr(ctx.lr), ctr(ctx.ctr), so(ctx.so), ov(ctx.ov), ca(ctx.ca) {
    memcpy(gpr, c.r, sizeof gpr);
    memcpy(fpr, c.f, sizeof fpr);
    memcpy(ps, c.ps1, sizeof ps);
    memcpy(cr, c.cr, sizeof cr);
    wr32(sp - frame, sp);  // back chain
    c.r[1] = sp - frame;
}
GuestScope::~GuestScope() {
    const u32 r2 = c.r[2];
    memcpy(c.r, gpr, sizeof gpr);
    c.r[1] = sp, c.r[2] = r2;
    memcpy(c.f, fpr, sizeof fpr);
    memcpy(c.ps1, ps, sizeof ps);
    memcpy(c.cr, cr, sizeof cr);
    c.lr = lr, c.ctr = ctr, c.so = so, c.ov = ov, c.ca = ca;
}

Entry* find(u32 obj) {
    for (Entry& e : s_entries)
        if (e.obj == obj && obj) return &e;
    return nullptr;
}
bool holdsFire(u32 obj) { return find(obj) != nullptr; }
bool controlsHandle(u32 handle) {
    return std::any_of(s_entries.begin(), s_entries.end(), [&](const Entry& e) { return e.obj && pk32(e.obj + 0x14) == handle; });
}
bool wokeFromSleep(u32 obj) {
    const Entry* e = find(obj);
    return e && e->wasAsleep;
}

void updated(Ctx&, Entry& e) {
    if (e.haveMount && e.t.smoothing > 0) {  // the chase camera's height eases toward the head (no walk bob)
        const double dt = std::clamp(double(pkf(gaddr::kGameFrameSeconds)), 0.0, 0.25);
        if (!e.camYSet) e.camY = e.mount[10], e.camYSet = true;
        e.camY += (e.mount[10] - e.camY) * (1.0 - std::exp(-dt / e.t.smoothing));
    } else if (e.haveMount) {
        e.camY = e.mount[10], e.camYSet = true;
    }
    if (s_cam.view != View::None && s_cam.obj == e.obj && camrig::available()) cameraPose(e);
}

void frame(Ctx& c, bool inMission, double) {
    if (!inMission) {
        for (Entry& e : s_entries) tell(e, "the mission ended");
        s_entries.clear();
        s_reqs.clear();
        if (s_cam.view != View::None) dropCamera();
        s_padOwned = false;
        modui::setDriving(false);
        setLook(false);
        return;
    }
    std::vector<Req> reqs;
    reqs.swap(s_reqs);
    for (Req& q : reqs) {
        if (q.kind == Req::Take) take(c, q);
        else releaseReq(c, q);
    }
    for (auto it = s_entries.begin(); it != s_entries.end();) {
        if (!alive(*it)) {
            Entry gone = *it;
            it = s_entries.erase(it);
            if (s_cam.obj == gone.obj) dropCamera();
            tell(gone, "destroyed");
            continue;
        }
        ++it;
    }
    bool pad = false;
    for (Entry& e : s_entries)
        if (e.source == Source::Pad) padInputs(e), pad = true;
    s_padOwned = pad;
    modui::setDriving(pad);  // (the mod windows tuck away while it is driven: the mouse looks round, not into them)
    setLook(pad && lookAllowed());
    if (s_cam.view != View::None && !find(s_cam.obj)) dropCamera();
}

bool rawSticks(double& sx, double& sy, double& cx, double& cy) {
    std::lock_guard lk(s_padMutex);
    if (!s_rawValid) return sx = sy = cx = cy = 0, false;
    sx = s_rawSx, sy = s_rawSy, cx = s_rawCx, cy = s_rawCy;
    return true;
}

void padBeforeMouse(const PADStatus& p1) {
    std::lock_guard lk(s_padMutex);
    s_rawValid = p1.err == PAD_ERR_NONE;
    s_rawSx = axis(p1.stickX), s_rawSy = axis(p1.stickY), s_rawCx = axis(p1.substickX), s_rawCy = axis(p1.substickY);
}

void filterPad(PADStatus& p1) {
    if (!s_padOwned || p1.err != PAD_ERR_NONE) {
        std::lock_guard lk(s_padMutex);
        s_pad = {};
        return;
    }
    {
        std::lock_guard lk(s_padMutex);
        if (s_rawValid) {
            s_pad.sx = s_rawSx, s_pad.sy = s_rawSy, s_pad.cx = s_rawCx, s_pad.cy = s_rawCy;
        } else {
            s_pad.sx = axis(p1.stickX), s_pad.sy = axis(p1.stickY);
            s_pad.cx = axis(p1.substickX), s_pad.cy = axis(p1.substickY);
        }
        s_pad.fire = (p1.button & PAD_BUTTON_A) || p1.triggerRight > 150;
        s_pad.centre = p1.button & PAD_TRIGGER_Z;
        s_pad.fast = p1.button & PAD_BUTTON_B;
        s_pad.valid = true;
    }
    // the game sees the controls idle while an object is driven; START and the d-pad stay its own
    p1.stickX = p1.stickY = p1.substickX = p1.substickY = 0;
    p1.triggerLeft = p1.triggerRight = 0;
    p1.button &= u16(PAD_BUTTON_START | PAD_BUTTON_UP | PAD_BUTTON_DOWN | PAD_BUTTON_LEFT | PAD_BUTTON_RIGHT);
}

void init() {
    (void)aurora::input::register_layer({
        .label = "red_two.control_look",
        .priority = aurora::input::kGameLayerPriority + 15,  // (over the free camera, under mod windows)
        .onEvent = onLookEvent,
        .capturesSource = [](const aurora::input::InputSource& src, void*) {
            return s_lookOn.load(std::memory_order_relaxed) && src.kind == aurora::input::InputSource::Kind::Mouse;
        },
        .pointerMode = [](void*) {
            return s_lookOn.load(std::memory_order_relaxed) ? aurora::input::PointerMode::Relative
                                                            : aurora::input::PointerMode::None;
        },
    });
}

namespace detail {
std::vector<Entry>& entries() { return s_entries; }
void queue(Req&& r) { s_reqs.push_back(std::move(r)); }
Cam& cam() { return s_cam; }
}  // namespace detail
}  // namespace rt::control

// ---- Lua ----------------------------------------------------------------------------------------
// control.take(h [, opts])        the engine takes it (input = "pad" | "script", speed, back_speed, accel, turn_rate,
//                                 head_rate, look_smoothing, mouse_sensitivity, head_yaw_max, pitch_up, pitch_down, fire_interval, collide, eye, back,
//                                 camera_smoothing, flip_head_yaw, flip_head_pitch, flip_turn, camera = "chase" | "mount" | "orbit",
//                                 done(h, why))
// control.release([h] [, "hold" | "ai"])   no h: every one
// control.input(h, {move, turn, look_yaw, look_pitch, fire})   -1..1 (fire true / false); kept until changed
// control.walk_to(h, {x, y, z} | nil [, speed])
// control.look_at(h, {x, y, z} | handle | nil)
// (weapon.fire(h [, n]) on a controlled object: queueFire below)
// control.state(h) / control.head(h) / control.set_head(h, {yaw, pitch, instant}) / control.controlled()
// control.camera(h | nil [, "chase" | "mount" | "orbit"] [, {yaw, pitch, distance, fov}])
namespace rt::lua::control {
namespace c = rt::control;
namespace {
c::Entry* entryOf(double id) {
    const u32 v = u32(int64_t(id));
    for (c::Entry& e : c::detail::entries())
        if (e.handle == v || e.obj == v) return &e;
    return nullptr;
}
c::Tuning tuning(const sol::optional<sol::table>& o) {
    c::Tuning t;
    if (!o) return t;
    const sol::table& x = *o;
    if (sol::optional<double> sp = x["speed"]) t.maxSpeed = std::clamp(*sp, 0.0, 500.0);
    t.backSpeed = std::clamp(x.get_or("back_speed", t.backSpeed), 0.0, 1.0);
    t.accel = std::clamp(x.get_or("accel", t.accel), 1.0, 1000.0);
    t.turnRate = std::clamp(x.get_or("turn_rate", t.turnRate), 0.0, 360.0);
    t.headRate = std::clamp(x.get_or("head_rate", t.headRate), 0.0, 720.0);
    t.lookSmoothing = std::clamp(x.get_or("look_smoothing", t.lookSmoothing), 0.0, 2.0);
    t.mouseScale = std::clamp(x.get_or("mouse_sensitivity", t.mouseScale), 0.05, 10.0);
    t.headYawMax = std::clamp(x.get_or("head_yaw_max", t.headYawMax), 0.0, 180.0);
    if (sol::optional<bool> all = x["turn_all"]) t.turnAll = *all ? 1 : 0;
    t.pitchUp = std::clamp(x.get_or("pitch_up", t.pitchUp), 0.0, 89.0);
    t.pitchDown = std::clamp(x.get_or("pitch_down", t.pitchDown), 0.0, 89.0);
    t.fireInterval = std::clamp(x.get_or("fire_interval", t.fireInterval), 0.05, 10.0);
    t.collide = x.get_or("collide", t.collide);
    t.eye = std::clamp(x.get_or("eye", t.eye), -100.0, 100.0);
    t.back = std::clamp(x.get_or("back", t.back), -100.0, 300.0);
    t.smoothing = std::clamp(x.get_or("camera_smoothing", t.smoothing), 0.0, 5.0);
    t.yawSign = x.get_or("flip_head_yaw", false) ? -1.0 : 1.0;
    t.pitchSign = x.get_or("flip_head_pitch", false) ? -1.0 : 1.0;
    t.turnSign = x.get_or("flip_turn", false) ? 1.0 : -1.0;
    return t;
}
bool point(const sol::object& o, double out[3]) {
    if (!o.is<sol::table>()) return false;
    const sol::table p = o.as<sol::table>();
    out[0] = p.get_or(1, p.get_or("x", 0.0)), out[1] = p.get_or(2, p.get_or("y", 0.0)), out[2] = p.get_or(3, p.get_or("z", 0.0));
    return true;
}
double pkfL(u32 a) { return double(bflt(peekGuest32(a))); }
sol::table vec(sol::state_view& lv, const double* v) {
    sol::table t = lv.create_table();
    t["x"] = v[0], t["y"] = v[1], t["z"] = v[2];
    return t;
}
}  // namespace

void reset() {
    for (c::Entry& e : c::detail::entries()) e.onEnd = {};
    c::Req r;
    r.kind = c::Req::Release;
    r.all = true;
    c::detail::queue(std::move(r));  // (held ones held again, the rest back to the AI; the camera goes back)
}

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("control");
    t["take"] = [](double h, sol::optional<sol::table> o) -> std::tuple<bool, std::string> {
        c::Req r;
        r.kind = c::Req::Take;
        r.id = h;
        r.t = tuning(o);
        r.gen = generation();
        if (o) {
            r.source = (*o).get_or("input", std::string("script")) == "pad" ? c::Source::Pad : c::Source::Script;
            r.camera = (*o).get_or("camera", std::string());
            if (r.camera == "none") r.camera.clear();
            sol::object done = (*o)["done"];
            if (done.get_type() == sol::type::function) r.done = makeCallback(done.as<sol::protected_function>());
        }
        c::detail::queue(std::move(r));
        return {true, ""};
    };
    t["release"] = [](sol::optional<double> h, sol::optional<std::string> to) {
        c::Req r;
        r.kind = c::Req::Release;
        r.all = !h;
        r.id = h.value_or(0.0);
        r.to = to.value_or("");
        c::detail::queue(std::move(r));
        return true;
    };
    t["input"] = [](double h, const sol::table& o) -> std::tuple<bool, std::string> {
        c::Entry* e = entryOf(h);
        if (!e) return {false, "not controlled (control.take first)"};
        if (e->source == c::Source::Pad) return {false, "it is pad-driven"};
        auto ax = [](double v) { return std::clamp(v, -1.0, 1.0); };
        if (sol::optional<double> v = o["move"]) e->in.move = ax(*v), e->walkTo = false;
        if (sol::optional<double> v = o["turn"]) e->in.turn = ax(*v), e->walkTo = false;
        sol::optional<double> ly = o["look_yaw"], lp = o["look_pitch"];
        if (ly || lp) e->look = c::Look::Input, e->in.lookYaw = ax(ly.value_or(0.0)), e->in.lookPitch = ax(lp.value_or(0.0));
        if (sol::optional<bool> f = o["fire"]) e->in.fire = *f;
        return {true, ""};
    };
    t["walk_to"] = [](double h, sol::object at, sol::optional<double> speed) -> std::tuple<bool, std::string> {
        c::Entry* e = entryOf(h);
        if (!e) return {false, "not controlled (control.take first)"};
        e->walkTo = point(at, e->walkPoint);
        e->walkSpeed = speed.value_or(-1.0);
        if (e->walkTo) e->in.move = e->in.turn = 0;
        return {true, ""};
    };
    t["look_at"] = [](double h, sol::object at) -> std::tuple<bool, std::string> {
        c::Entry* e = entryOf(h);
        if (!e) return {false, "not controlled (control.take first)"};
        if (point(at, e->lookPoint)) {
            e->look = c::Look::Point;
        } else if (at.is<double>()) {
            const u32 v = u32(int64_t(at.as<double>()));
            const u32 o = rt::worldspawn::spawnedObject(v) ? rt::worldspawn::spawnedObject(v) : v;
            if ((o & 3) || !peekGuest32(o + 0x80)) return {false, "look_at: no such object"};
            e->look = c::Look::Object, e->lookObj = o, e->lookObjVt = peekGuest32(o + 0x80);
        } else {
            e->look = c::Look::Input, e->in.lookYaw = e->in.lookPitch = 0;  // (nil: the head stays where it is)
        }
        return {true, ""};
    };
    t["set_head"] = [](double h, const sol::table& o) -> std::tuple<bool, std::string> {
        c::Entry* e = entryOf(h);
        if (!e) return {false, "not controlled (control.take first)"};
        e->look = c::Look::Angles;
        e->wantYaw = c::headYawIn(e->t, o.get_or("yaw", e->headYaw));
        e->wantPitch = std::clamp(o.get_or("pitch", e->headPitch), -e->t.pitchDown, e->t.pitchUp);
        if (o.get_or("instant", false)) e->headYaw = e->wantYaw, e->headPitch = e->wantPitch;  // (keyframe playback)
        return {true, ""};
    };
    t["state"] = [](double h, sol::this_state s) -> sol::object {
        const c::Entry* e = entryOf(h);
        if (!e) return sol::make_object(s, sol::lua_nil);
        sol::state_view lv(s);
        sol::table o = lv.create_table();
        o["handle"] = double(e->handle);
        o["object"] = double(e->obj);
        o["kind"] = std::string(e->kind == c::Kind::Walker ? rt::walker::kindName(*e) : "turret");
        o["input"] = std::string(e->source == c::Source::Pad ? "pad" : "script");
        o["x"] = pkfL(e->obj + 0xA8), o["y"] = pkfL(e->obj + 0xAC), o["z"] = pkfL(e->obj + 0xB0);
        o["heading"] = e->heading;
        o["speed"] = e->speed;
        o["max_speed"] = e->t.maxSpeed;
        o["head_yaw"] = e->headYaw, o["head_pitch"] = e->headPitch;
        o["blocked"] = e->blocked;
        o["walking_to"] = e->walkTo;
        o["health"] = double(s32(peekGuest32(e->obj + 0xE4)));
        return sol::make_object(s, o);
    };
    t["head"] = [](double h, sol::this_state s) -> sol::object {
        const c::Entry* e = entryOf(h);
        if (!e) return sol::make_object(s, sol::lua_nil);
        sol::state_view lv(s);
        sol::table o = lv.create_table();
        o["yaw"] = e->headYaw, o["pitch"] = e->headPitch;
        o["heading"] = e->heading;
        if (e->haveMount) {
            o["x"] = e->mount[9], o["y"] = e->mount[10], o["z"] = e->mount[11];
            o["right"] = vec(lv, e->mount), o["up"] = vec(lv, e->mount + 3), o["forward"] = vec(lv, e->mount + 6);
        }
        return sol::make_object(s, o);
    };
    t["controlled"] = [](sol::this_state s) {
        sol::state_view lv(s);
        sol::table o = lv.create_table();
        int i = 1;
        for (const c::Entry& e : c::detail::entries()) o[i++] = double(e.handle ? e.handle : e.obj);
        return o;
    };
    // input.stick() -> sx, sy, cx, cy: port 1's main and C sticks, -1..1 (right / up positive, small deadzone), as the
    // controller or keyboard gave them before mouse flying. Read only: the game still gets them (the Hangar's turntable).
    {
        sol::object io = lua["input"];
        sol::table input = io.is<sol::table>() ? io.as<sol::table>() : lua.create_named_table("input");
        input["stick"] = []() -> std::tuple<double, double, double, double> {
            double sx, sy, cx, cy;
            c::rawSticks(sx, sy, cx, cy);
            return {sx, sy, cx, cy};
        };
    }
    t["camera"] = [](sol::optional<double> h, sol::optional<std::string> view, sol::optional<sol::table> opts) -> std::tuple<bool, std::string> {
        c::Cam& cam = c::detail::cam();
        if (!h || !view || *view == "none") {
            if (cam.view != c::View::None) rt::camrig::release("control");
            cam = {};
            return {true, ""};
        }
        c::Entry* e = entryOf(*h);
        if (!e) return {false, "not controlled (control.take first)"};
        const c::View v = *view == "mount" ? c::View::Mount : *view == "orbit" ? c::View::Orbit : c::View::Chase;
        if (cam.view == c::View::None) rt::camrig::take("control");
        cam.obj = e->obj, cam.view = v;
        if (opts) {
            cam.orbitYaw = (*opts).get_or("yaw", cam.orbitYaw);
            cam.orbitPitch = std::clamp((*opts).get_or("pitch", cam.orbitPitch), -89.0, 89.0);
            cam.orbitDist = std::clamp((*opts).get_or("distance", cam.orbitDist), 2.0, 5000.0);
            cam.fov = std::clamp((*opts).get_or("fov", cam.fov), 0.0, 150.0);
        }
        e->camYSet = false;
        return {true, ""};
    };
}
// weapon.fire(h, n) on an object control.take drives (world_spawn.cpp; API 2.5 merged control.fire into it): n bolts,
// one per its fire_interval, the guns taking turns. false: not controlled.
bool queueFire(double h, int n) {
    c::Entry* e = entryOf(h);
    if (!e) return false;
    e->fireQueued = std::clamp(e->fireQueued + n, 0, 16);
    return true;
}
}  // namespace rt::lua::control
