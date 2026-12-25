// The camera rig: our own fixed view in the game's camera (camera_rig.h has the why and the how).
//
// Decoded 2026-12-01 (static, main.dol; API\research\camera\CAMERA.md):
//   camera object [0x80095DC8], 0xE34 bytes: +0x384 view drawn, +0x704 view wanted, +0xA84 view blended from,
//   +0xE04 has a view, +0xE08 blend time (0 = none), +0xE20 the player view mode CameraAttach takes
//   CameraPushView 7FC19374(camera r3, view r4, r5, r6 = 2, r7 = 5, blend f1): f1 == 0 (or no view yet) copies
//     the view into +0x704 at once; else the old one goes to +0xA84 and a blend starts (7FC19A04)
//   CameraUpdate 7FC19638(camera r3, f1): updates +0x704 (and +0xA84 while blending) with CameraViewUpdate?
//     7FC17A98, then copies / blends them into +0x384. Its only caller is CameraFrameUpdate 7FC1CDF8.
//   A view: +0x00 left, +0x0C up, +0x18 forward, +0x24 eye; +0x268 eye mode (0 fixed, 1 rides handle +0x29C,
//     2 looks at +0x290); +0x26C flags (0x4 chases target handle +0x2F8); +0x270 fov; +0x2BC eye model node;
//     +0x350; +0x378 view kind (CameraUpdate runs extra player code for kinds 0xE..0x11: 0x10 autopilot).
//   A fixed view (mode 0, no flags) is left where its vectors are: CameraViewUpdate only rebuilds its
//   matrices (+0x44 camera -> world, +0x74 world -> camera) from them.
#include "camera_rig.h"
#include "control.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"
#include "gfx/hyperspace.h"

#include <algorithm>
#include <cmath>
#include <mutex>

namespace rt::camrig {
namespace {

constexpr u32 kViewDrawn = 0x384, kViewWanted = 0x704;
constexpr u32 kViewSize = 0x380;
constexpr u32 kEyeMode = 0x268, kFlags = 0x26C, kFov = 0x270, kEyeHandle = 0x29C, kEyeNode = 0x2BC,
              kTargetHandle = 0x2F8, kKind = 0x378;
constexpr u32 kModeForAttach = 0xE20;
constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

struct Holder {
    std::string name;
    Pose pose;
};

std::recursive_mutex s_mu;  // (recursive: giving back calls CameraAttach, which pushes through our hook)
std::vector<Holder> s_holders;   // the last one is shown
u32 s_cam = 0;                   // the camera object the rig's view is in (0: none)
bool s_active = false;           // our view is in s_cam
bool s_inOwnPush = false;        // our own CameraPushView call (let through)
double s_gameFov = 60.0;
double s_leftSign = -1.0;
double s_releaseBlend = 0.5;
u32 s_kind = 0;                  // the view kind our view keeps (the game's, unless a special one)
// the game's last push while held
bool s_haveHeld = false;
u32 s_held[kViewSize / 4] = {};
u32 s_heldR5 = 0, s_heldR6 = 2, s_heldR7 = 5;
double s_heldBlend = 0.0;
u32 s_heldLr = 0;
u64 s_heldCount = 0;
// the lens (lensZoom ...): its clock (real seconds, the frame times CameraUpdate gets), the zoom and the sway
double s_lensClock = 0.0;
struct LensZoom {
    bool on = false;
    double from = 0.0, to = 0.0;  // fov degrees (to 0: back to the view's own)
    double start = 0.0, secs = 0.0;
    bool ease = true;
    u32 fitObj = 0;               // a ZOOM FIT: the object, its half size, the share of the screen
    double fitRadius = 0.0, fitShare = 0.0;
    double now = 0.0;             // the fov it gave last frame
} s_zoom;
struct LensSway {
    double from = 0.0, to = 0.0, start = 0.0, secs = 0.0;
} s_sway;
// the FOV kick (fovKick): from fov back to the view's own; the wanted view's fov it wrote this frame (put back after)
struct FovKick {
    bool on = false;
    double fov = 0.0, start = 0.0, secs = 0.0;
    u32 addr = 0, saved = 0, wrote = 0;
} s_kick;

u32 cameraNow() {
    if (pk32(gaddr::kMainMode) != 3) return 0;
    const u32 cam = pk32(gaddr::kCameraPtr);
    return guestPtr(cam) ? cam : 0;
}

void readPose(u32 view, Pose& p) {
    for (int i = 0; i < 12; i++) p.m[i] = bflt(rd32(view + u32(i) * 4));
    p.fov = s2d(rd32(view + kFov));
}
void writePose(u32 view, const Pose& p) {
    for (int i = 0; i < 12; i++) wr32(view + u32(i) * 4, fbits(p.m[i]));
    wr32(view + kFov, d2s(p.fov > 0.5 && p.fov < 170.0 ? p.fov : s_gameFov));
}
bool finitePose(const Pose& p) {
    for (float f : p.m)
        if (!std::isfinite(f) || std::fabs(f) > 3e6f) return false;
    return true;
}
double lensWander(double t, double seed) {
    constexpr double k2Pi = 2.0 * kPi;
    return 0.50 * std::sin(k2Pi * 0.23 * t + seed) + 0.28 * std::sin(k2Pi * 0.57 * t + 1.7 * seed + 0.9) +
           0.15 * std::sin(k2Pi * 1.31 * t + 2.3 * seed + 2.1) + 0.07 * std::sin(k2Pi * 2.9 * t + 3.1 * seed + 0.4);
}
double lensFrac(double start, double secs, bool ease) {
    double f = secs > 0 ? std::clamp((s_lensClock - start) / secs, 0.0, 1.0) : 1.0;
    return ease ? f * f * (3.0 - 2.0 * f) : f;
}
// the lens laid over p (the shown holder's pose), at the lens clock
void applyLens(Pose& p) {
    const double own = p.fov > 0.5 && p.fov < 170.0 ? p.fov : s_gameFov;
    double fov = own;
    if (s_zoom.on) {
        double to = s_zoom.to > 0 ? s_zoom.to : own;
        if (s_zoom.fitObj) {
            const u32 o = s_zoom.fitObj;
            const double d = std::sqrt(std::pow(pkf(o + 0xA8) - p.m[9], 2.0) + std::pow(pkf(o + 0xAC) - p.m[10], 2.0) +
                                       std::pow(pkf(o + 0xB0) - p.m[11], 2.0));
            if (guestPtr(o) && std::isfinite(d) && d > 1.0)
                to = std::clamp(2.0 * std::atan(s_zoom.fitRadius / (d * s_zoom.fitShare)) / kDeg, 1.0, 120.0);
            else
                s_zoom.fitObj = 0, s_zoom.to = s_zoom.now > 0 ? s_zoom.now : own;  // (gone: hold where it was)
        }
        const double from = s_zoom.from > 0 ? s_zoom.from : own;
        const double f = lensFrac(s_zoom.start, s_zoom.secs, s_zoom.ease);
        const auto lt = [](double v) { return std::log(std::tan(std::clamp(v, 1.0, 170.0) * kDeg / 2.0)); };
        fov = std::atan(std::exp(lt(from) + (lt(to) - lt(from)) * f)) * 2.0 / kDeg;
        s_zoom.now = fov;
        if (f >= 1.0 && s_zoom.to <= 0 && !s_zoom.fitObj) s_zoom.on = false;  // (back at the view's own)
        p.fov = fov;
    }
    const double k = s_sway.from + (s_sway.to - s_sway.from) * lensFrac(s_sway.start, s_sway.secs, true);
    if (k > 0.0) {
        const double t = s_lensClock;
        const double lens = std::clamp(std::sqrt(fov / std::max(own, 1.0)), 0.3, 1.5);
        // turned about its own up (yaw) and left (pitch) axes, then rolled: the view's own turn (and roll) kept
        const auto turn = [&](const float axis[3], double deg) {
            double a[3] = {axis[0], axis[1], axis[2]};
            const double l = std::sqrt(a[0] * a[0] + a[1] * a[1] + a[2] * a[2]);
            if (l < 1e-6) return;
            for (double& v : a) v /= l;
            const double r = deg * kDeg, cs = std::cos(r), sn = std::sin(r);
            for (int row = 0; row < 3; row++) {  // Rodrigues on left, up, forward
                const double v[3] = {p.m[3 * row], p.m[3 * row + 1], p.m[3 * row + 2]};
                const double d = a[0] * v[0] + a[1] * v[1] + a[2] * v[2];
                const double x[3] = {a[1] * v[2] - a[2] * v[1], a[2] * v[0] - a[0] * v[2], a[0] * v[1] - a[1] * v[0]};
                for (int i = 0; i < 3; i++) p.m[3 * row + i] = float(v[i] * cs + x[i] * sn + a[i] * d * (1.0 - cs));
            }
        };
        const float up[3] = {p.m[3], p.m[4], p.m[5]};
        turn(up, k * lens * 0.45 * lensWander(t, 0.0));
        const float left[3] = {p.m[0], p.m[1], p.m[2]};
        turn(left, k * lens * 0.35 * lensWander(t + 17.3, 1.9));
        addRoll(p, k * 0.6 * lensWander(t + 41.7, 3.7));
        p.m[9] += float(k * 0.5 * lensWander(t + 5.1, 4.4));
        p.m[10] += float(k * 0.5 * lensWander(t + 9.7, 5.3));
        p.m[11] += float(k * 0.5 * lensWander(t + 13.3, 6.1));
    }
}

// finite, with a forward vector (an all-zero pose is a holder that never got one)
bool usable(const Pose& p) { return finitePose(p) && double(p.m[6]) * p.m[6] + double(p.m[7]) * p.m[7] + double(p.m[8]) * p.m[8] > 0.25; }

// a fixed view: no eye ride, no target, no behaviour flags; the kind kept unless the game runs player code for it
void makeFixed(u32 view) {
    wr32(view + kEyeMode, 0);
    wr32(view + kFlags, 0);
    wr32(view + kEyeHandle, 0xFFFFFFFFu);
    wr32(view + kTargetHandle, 0xFFFFFFFFu);
    wr32(view + kEyeNode, 0xFFFFFFFFu);
    wr32(view + kKind, s_kind);
}

// a view built from `words` (0x380 bytes) pushed into the camera with our own call (the hook lets it through)
void pushView(Ctx& c, u32 cam, const u32* words, u32 r5, u32 r6, u32 r7, double blend) {
    const u32 buf = (c.r[1] - 0x1000u) & ~0xFu;  // the view on the stack, below the call's own frame
    for (u32 i = 0; i < kViewSize / 4; i++) wr32(buf + i * 4, words[i]);
    s_inOwnPush = true;
    ::rt::control::guestCall(c, gfn::CameraPushView_orig, {cam, buf, r5, r6, r7}, {rsingle(blend)}, buf);
    s_inOwnPush = false;
}

bool handleAlive(Ctx& c, u32 h) {
    if (h == 0xFFFFFFFFu || h == 0) return true;  // (none)
    return ::rt::control::guestCall(c, gfn::HandleToObject, h) != 0;
}

// take the camera: our fixed view, starting where the camera is now, in at once (no blend)
void takeCamera(Ctx& c, u32 cam) {
    s_cam = cam;
    Pose now;
    readPose(cam + kViewDrawn, now);
    if (now.fov > 1.0 && now.fov < 170.0) s_gameFov = now.fov;
    {  // which way +0x00 points: along our right or against it (left, as the code reads)
        const double f[3] = {now.m[6], now.m[7], now.m[8]};
        double r[3] = {-f[2], 0.0, f[0]};  // cross((0,1,0), back) with back = -f
        const double rl = std::sqrt(r[0] * r[0] + r[2] * r[2]);
        const double vl = std::sqrt(double(now.m[0]) * now.m[0] + double(now.m[1]) * now.m[1] + double(now.m[2]) * now.m[2]);
        if (rl > 1e-3 && vl > 1e-3) s_leftSign = (now.m[0] * r[0] + now.m[2] * r[2]) / (rl * vl) > 0 ? 1.0 : -1.0;
    }
    const u32 kind = rd32(cam + kViewDrawn + kKind);
    s_kind = kind >= 0xE && kind <= 0x11 ? 0 : kind;
    u32 words[kViewSize / 4];
    for (u32 i = 0; i < kViewSize / 4; i++) words[i] = rd32(cam + kViewDrawn + i * 4);
    const u32 tmp = (c.r[1] - 0x1400u) & ~0xFu;  // build it in guest memory to reuse makeFixed / writePose
    for (u32 i = 0; i < kViewSize / 4; i++) wr32(tmp + i * 4, words[i]);
    makeFixed(tmp);
    Pose& held = s_holders.back().pose;
    if (!usable(held)) held = now, held.fov = 0.0;  // (start where the camera is)
    const Pose start = held;
    writePose(tmp, start);
    for (u32 i = 0; i < kViewSize / 4; i++) words[i] = rd32(tmp + i * 4);
    pushView(c, cam, words, 0, 2, 5, 0.0);
    s_active = true;
    s_haveHeld = false;
    logf("camrig", "camera %08X taken by %s: eye (%.0f, %.0f, %.0f), fov %.1f, kind %u, left sign %+.0f", cam,
         s_holders.back().name.c_str(), start.m[9], start.m[10], start.m[11], s_gameFov, kind, s_leftSign);
}

// give it back: the game's last push while held, else the player's chase view, else stay
void giveBack(Ctx& c, u32 cam) {
    s_active = false;
    const double blend = std::max(0.0, s_releaseBlend);
    if (s_haveHeld && handleAlive(c, s_held[kEyeHandle / 4]) && handleAlive(c, s_held[kTargetHandle / 4])) {
        pushView(c, cam, s_held, s_heldR5, s_heldR6, s_heldR7, blend);
        logf("camrig", "camera given back: the game's view kind %u (pushed from %08X)", s_held[kKind / 4], s_heldLr);
    } else if (const u32 craft = pk32(gaddr::kPlayer); guestPtr(craft)) {
        const u32 mode = rd32(cam + kModeForAttach);
        ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = cam, t.r[4] = mode, t.f[1] = t.ps1[1] = rsingle(blend); }, gfn::CameraAttach);
        logf("camrig", "camera given back to the player's craft (mode %u)", mode);
    } else {
        logf("camrig", "camera given back: no game view and no craft, it stays where it is");
    }
    s_haveHeld = false;
}

}  // namespace

void take(const std::string& who) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    Holder h{who, {}};
    h.pose.m[6] = h.pose.m[7] = h.pose.m[8] = 0.f;  // (no pose yet: not usable(), so it starts where the camera is)
    for (auto it = s_holders.begin(); it != s_holders.end(); ++it)
        if (it->name == who) {
            h = *it;
            s_holders.erase(it);
            break;
        }
    if (!usable(h.pose)) {
        if (const u32 cam = cameraNow()) readPose(cam + kViewDrawn, h.pose), h.pose.fov = 0.0;  // (start where the camera is)
    }
    s_holders.push_back(h);
}
void takeBelow(const std::string& who) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    if (std::any_of(s_holders.begin(), s_holders.end(), [&](const Holder& h) { return h.name == who; })) return;
    Holder h{who, {}};
    h.pose.m[6] = h.pose.m[7] = h.pose.m[8] = 0.f;  // (no pose yet: not usable())
    if (const u32 cam = cameraNow()) readPose(cam + kViewDrawn, h.pose), h.pose.fov = 0.0;  // (start where the camera is)
    s_holders.insert(s_holders.begin(), h);
}
void release(const std::string& who) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    std::erase_if(s_holders, [&](const Holder& h) { return h.name == who; });
}
bool holds(const std::string& who) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    return std::any_of(s_holders.begin(), s_holders.end(), [&](const Holder& h) { return h.name == who; });
}
std::string owner() {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    return s_holders.empty() ? std::string() : s_holders.back().name;
}
bool active() {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    return s_active;
}
bool available() { return cameraNow() != 0; }
void setPose(const std::string& who, const Pose& p) {
    if (!usable(p)) return;
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    for (Holder& h : s_holders)
        if (h.name == who) h.pose = p;
}
bool pose(const std::string& who, Pose& out) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    for (const Holder& h : s_holders)
        if (h.name == who) {
            out = h.pose;
            return true;
        }
    return false;
}
bool currentPose(Pose& out) {
    const u32 cam = cameraNow();
    if (!cam) return false;
    readPose(cam + kViewDrawn, out);
    return finitePose(out);
}
double gameFov() {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    return s_gameFov;
}
double leftSign() {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    return s_leftSign;
}
Pose fromAngles(double x, double y, double z, double yawDeg, double pitchDeg, double fov) {
    const double yaw = yawDeg * kDeg, pitch = std::clamp(pitchDeg, -89.5, 89.5) * kDeg;
    const double f[3] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    const double b[3] = {-f[0], -f[1], -f[2]};
    double r[3] = {b[2], 0.0, -b[0]};  // cross((0,1,0), back)
    const double rl = std::sqrt(r[0] * r[0] + r[2] * r[2]);
    if (rl > 1e-9) r[0] /= rl, r[2] /= rl;
    else r[0] = 1, r[2] = 0;
    const double u[3] = {b[1] * r[2] - b[2] * r[1], b[2] * r[0] - b[0] * r[2], b[0] * r[1] - b[1] * r[0]};  // cross(back, right)
    const double ls = leftSign();
    Pose p;
    for (int k = 0; k < 3; k++) {
        p.m[k] = float(r[k] * ls);
        p.m[3 + k] = float(u[k]);
        p.m[6 + k] = float(f[k]);
    }
    p.m[9] = float(x), p.m[10] = float(y), p.m[11] = float(z);
    p.fov = fov;
    return p;
}
void addRoll(Pose& p, double rollDeg) {
    if (!std::isfinite(rollDeg) || rollDeg == 0.0) return;
    const double a = rollDeg * kDeg, cs = std::cos(a), sn = std::sin(a);
    for (int k = 0; k < 3; k++) {  // (left and up turned about forward; both stay unit and square)
        const double l = p.m[k], u = p.m[3 + k];
        p.m[k] = float(l * cs + u * sn);
        p.m[3 + k] = float(u * cs - l * sn);
    }
}
void lensZoom(double fov, double secs, bool ease) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    const double now = s_zoom.on ? s_zoom.now : 0.0;
    s_zoom = LensZoom{};
    s_zoom.on = fov > 0 || now > 0;
    s_zoom.from = now, s_zoom.to = fov > 0 ? std::clamp(fov, 1.0, 120.0) : 0.0;
    s_zoom.start = s_lensClock, s_zoom.secs = std::max(0.0, secs), s_zoom.ease = ease, s_zoom.now = now;
}
void lensZoomFit(u32 obj, double radius, double share, double secs, bool ease) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    const double now = s_zoom.on ? s_zoom.now : 0.0;
    s_zoom = LensZoom{};
    s_zoom.on = true;
    s_zoom.from = now;
    s_zoom.fitObj = obj, s_zoom.fitRadius = std::max(radius, 0.5), s_zoom.fitShare = std::clamp(share, 0.05, 1.0);
    s_zoom.start = s_lensClock, s_zoom.secs = std::max(0.0, secs), s_zoom.ease = ease, s_zoom.now = now;
}
void lensHandheld(double amount, double secs) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    const double now = s_sway.from + (s_sway.to - s_sway.from) * lensFrac(s_sway.start, s_sway.secs, true);
    s_sway = LensSway{now, std::clamp(amount, 0.0, 3.0), s_lensClock, std::max(0.0, secs)};
}
// the kick's fov at f (0..1 through it) over a view whose own fov is `own`: eased in and out (wide for a while, then
// back; 2026-12-15 after testing), in tan space (an even zoom)
static double kickedFov(double own, double f) {
    const double e = f * f * (3.0 - 2.0 * f);
    auto lt = [](double d) { return std::log(std::tan(d * kDeg * 0.5)); };
    return std::atan(std::exp(lt(s_kick.fov) + (lt(own) - lt(s_kick.fov)) * e)) * 2.0 / kDeg;
}
void fovKick(double fov, double secs) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    s_kick.on = fov > 0.5 && fov < 170.0 && secs > 0.0;
    s_kick.fov = fov, s_kick.start = s_lensClock, s_kick.secs = secs;
}
void lensState(double& fov, double& handheld) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    fov = s_zoom.on ? s_zoom.now : 0.0;
    handheld = s_sway.from + (s_sway.to - s_sway.from) * lensFrac(s_sway.start, s_sway.secs, true);
}
void toAngles(const Pose& p, double& x, double& y, double& z, double& yawDeg, double& pitchDeg) {
    x = p.m[9], y = p.m[10], z = p.m[11];
    double f[3] = {p.m[6], p.m[7], p.m[8]};
    const double l = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    if (l < 1e-9) {
        yawDeg = pitchDeg = 0;
        return;
    }
    for (double& v : f) v /= l;
    pitchDeg = std::asin(std::clamp(f[1], -1.0, 1.0)) / kDeg;
    yawDeg = std::atan2(f[0], f[2]) / kDeg;
}
double releaseBlend() {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    return s_releaseBlend;
}
void setReleaseBlend(double s) {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    s_releaseBlend = std::clamp(s, 0.0, 5.0);
}
int heldKind() {
    std::lock_guard<std::recursive_mutex> lk(s_mu);
    return s_haveHeld ? int(s_held[kKind / 4]) : -1;
}

// CameraUpdate (camera r3): before the game's body, take / give back / write our pose into the wanted view
void onCameraUpdate(Ctx& c) {
    {
        std::lock_guard<std::recursive_mutex> lk(s_mu);
        const u32 cam = c.r[3];
        if (const double dt = c.f[1]; std::isfinite(dt) && dt > 0.0 && dt < 0.5) s_lensClock += dt;
        const bool inMission = pk32(gaddr::kMainMode) == 3 && cam == pk32(gaddr::kCameraPtr) && guestPtr(cam);
        if (s_active && (cam != s_cam || !inMission)) {  // another camera object: a new level (or out of the mission)
            if (cam == s_cam || !inMission) logf("camrig", "camera %08X left (mission over)", s_cam);
            s_active = false, s_haveHeld = false, s_cam = 0;
        }
        if (inMission) {
            if (!s_holders.empty() && !s_active) takeCamera(c, cam);
            else if (s_holders.empty() && s_active) giveBack(c, cam);
            if (s_active && usable(s_holders.back().pose)) {
                const u32 v = cam + kViewWanted;
                makeFixed(v);
                Pose shown = s_holders.back().pose;
                applyLens(shown);
                writePose(v, usable(shown) ? shown : s_holders.back().pose);
            }
            // the hyperspace exit's push (its clock, the craft and the chase camera carried forward)
            gfx::hyper::cameraStep(cam, c.f[1], s_active);
            // the FOV kick: the wanted view's fov eased from the kick back to its own, for this update only
            s_kick.addr = 0;
            if (s_kick.on) {
                const double f = lensFrac(s_kick.start, s_kick.secs, false);
                const u32 a = cam + kViewWanted + kFov, raw = rd32(a);
                const double own = s2d(raw);
                if (f >= 1.0) {
                    s_kick.on = false;
                } else if (own > 0.5 && own < 170.0) {
                    s_kick.addr = a, s_kick.saved = raw, s_kick.wrote = d2s(kickedFov(own, f));
                    wr32(a, s_kick.wrote);
                }
            }
        }
    }
    const u32 cam = c.r[3];
    gfn::CameraUpdate_orig(c);
    {
        std::lock_guard<std::recursive_mutex> lk(s_mu);
        // the hyperspace exit: the chase camera kept on the craft (the game's chase eye lags far behind the push)
        gfx::hyper::cameraAfter(cam, s_active);
        if (s_kick.addr) {
            // the view's own fov back in the wanted view (the game, or the rig's next pose, sees its own value next frame)
            if (rd32(s_kick.addr) == s_kick.wrote) wr32(s_kick.addr, s_kick.saved);
            // a view whose fov the game set again in its update (the drawn one has its own, not ours): the drawn view
            // gets the kick straight (CameraUpdate copies the wanted view into it every frame, so nothing to put back)
            const u32 d = cam + kViewDrawn + kFov, raw = rd32(d);
            const double own = s2d(raw);
            if (raw != s_kick.wrote && own > 0.5 && own < 170.0)
                wr32(d, d2s(kickedFov(own, lensFrac(s_kick.start, s_kick.secs, false))));
        }
        s_kick.addr = 0;
    }
}

// CameraPushView (camera r3, view r4, r5, r6, r7, blend f1): while the rig holds the camera, the game's view is
// kept for later instead of applied
void onPushView(Ctx& c) {
    {
        std::lock_guard<std::recursive_mutex> lk(s_mu);
        if (s_active && !s_inOwnPush && c.r[3] == s_cam && guestPtr(c.r[4])) {
            for (u32 i = 0; i < kViewSize / 4; i++) s_held[i] = rd32(c.r[4] + i * 4);
            s_heldR5 = c.r[5], s_heldR6 = c.r[6], s_heldR7 = c.r[7];
            s_heldBlend = c.f[1];
            s_heldLr = c.lr;
            s_haveHeld = true;
            if (s_heldCount++ < 50)
                logf("camrig", "game view kept for later (kind %u, from %08X, blend %.2f)", s_held[kKind / 4], u32(c.lr), c.f[1]);
            return;
        }
    }
    gfn::CameraPushView_orig(c);
}

}  // namespace rt::camrig

namespace rt {
// hooks.txt: hle CameraUpdate, hle CameraPushView (camera_rig.cpp)
void hle_CameraUpdate(Ctx& c) { camrig::onCameraUpdate(c); }
void hle_CameraPushView(Ctx& c) { camrig::onPushView(c); }
}  // namespace rt
