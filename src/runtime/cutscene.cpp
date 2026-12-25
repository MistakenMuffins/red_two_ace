// Custom cutscenes (cutscene.h): a level's cutscenes, their scenes, their files and the player that shows them.
#include "cutscene.h"
#include "hi_detail.h"
#include "lua_core.h"
#include "lua_atat.h"

#include "camera_rig.h"
#include "control.h"
#include "craft_swap.h"
#include "craft_variant.h"
#include "cutscene_data.h"
#include "entity_skins.h"
#include "ext.h"
#include "walker.h"
#include "custom_level.h"
#include "object_track.h"
#include "camera_api.h"
#include "game_constants.h"
#include "group_ctrl.h"
#include "guns.h"
#include "hardpoints.h"
#include "lua_menu.h"
#include "lua_voice.h"
#include "mod_list.h"
#include "model_nodes.h"
#include "objects.h"
#include "play_mode.h"
#include "scene_graph.h"
#include "shuttle.h"
#include "spline_path.h"
#include "trigger_zones.h"
#include "world_spawn.h"

#include "game_funcs.h"
#include "game_addrs.h"
#include "lang.h"
#include "runtime.h"

#include <aurora/input.hpp>
#include <dolphin/pad.h>
#include <imgui.h>
#include <nlohmann/json.hpp>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_timer.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <filesystem>
#include <mutex>
#include <fstream>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace rt::gfx {
void toast(const std::string& text);  // gfx/menu.cpp
}

namespace rt::cutscene {
namespace fs = std::filesystem;
using namespace detail;  // (cutscene_data.h: the types, json, sg)

namespace detail {

constexpr const char* kRig = "scene";        // the camera rig's holder while a scene shows
constexpr double kMinLength = 0.5;
constexpr double kMaxFade = 10.0, kMaxGap = 10.0;
constexpr double kMaxStep = 0.25;            // the longest scene clock step (a hitch)
constexpr double kBarAspect = 2.105;         // the letterbox's frame (the original scenes' camera aspect)
constexpr double kBarSlide = 0.4;            // real seconds the bars take to slide in / out
constexpr double kBackFade = 0.5;            // real seconds the picture takes to come back after a cutscene
constexpr size_t kMaxName = 32;
constexpr size_t kMaxEvents = 256;           // a scene's graph events
constexpr double kFormation = 40.0;          // a flight group's MOVE: its fighters' spacing in their V (world units)
constexpr u32 kButtonA = 0x0100, kButtonB = 0x0200, kButtonStart = 0x1000;


// ---- the cutscenes and their scenes ---------------------------------------------------------------------------------
std::vector<Cut> s_cuts;   // in number order
int s_edit = 0;            // the cutscene the editor works on: the free camera's shots are its scenes (0: none)
bool s_loaded = false;     // a custom level's cutscenes (its folder): the shots follow them
bool s_wasPlaying = false; // the level played (its craft flies) last frame: the entrance cutscenes start on the change
// THE MISSION GRAPH (scene_graph.h; 2026-12-10: "a graph editor but for the level itself, mission timer"): the
// level's own events on its own clock, kept in cutscenes\mission.json. Its clock starts at 0 when the player gets
// control (the chosen option: the entrance cutscenes and the fly-in over, the craft flying) and stands still while a cutscene
// plays or the game is paused; a play test that stops starts it again. The graph's commands name it as cutscene -1.
Scene s_mission;           // its events (only its events and otherEvents are used)
double s_missionT = -1;    // its clock now (-1: the player has no control yet, or nothing plays)
std::vector<Cue> s_cues;
std::vector<u32> s_ffHits;  // (play) objects of the player's side the player hit since the last frame (friendlyHit)
std::vector<int> s_wavesDown;  // (play) the ATTACK waves shot down this play (waveDestroyed); + 100 / 200: challenge
                               // wave starts / ends (cwKey)
std::vector<std::pair<int, int>> s_lost;  // (play) an objective card's number, how many of its ships are gone (objective_lost)
std::vector<std::pair<int, std::string>> s_lossCards;
int s_missionShow = 1;     // the mission graph's timeline the editor shows (1 MISSION START, 2.. s_cues[n - 2])
int s_seq = 1, s_seqs = 1;  // sequences (cutscene_data.h Cue)
int s_seqCut = 0;           // the cutscene a REAL PLAY that starts at s_seq (2 and up) begins with
bool s_seqNew = false;      // (play) s_seq goes on to its START timeline once the player has control
bool s_missionAll = false;
bool s_missionLua = false; // the level has scripts\mission.lua (load)
bool s_missionEnded = false;  // (play) a mission graph WIN / LOSE went off: nothing more of the graph runs (one end)
// cutscene.preview_mission (2026-12-23): the graph runs in the editor's PLAY too (no craft): its WIN, LOSE and PLAY
// CUTSCENE are only told, STOP puts back what its events did (worldspawn::sceneEnd, "mission_preview" for the scripts)
bool s_preview = false;
bool s_previewSong = false;  // a MUSIC event of it went off: silent again at STOP

// ---- flight groups (group_ctrl.h; 2026-12-08: "support for the new flight group controller"): a GROUP row's id
// is sg::kGroupIds + its place in s_groupNames (the files name it by the group's name: it holds across save / load).
// Its MOVE drives the controller along the path (its members follow as in play, STRICT / LOOSE; the scrub puts them on
// their spots); its other events work on every member. A member's own MOVE has that member for the MOVE's time; a
// WAKE, BOOM, LAND, TAKE OFF or DROP (its own or its group's) lets it go of its group until the cutscene ends, a
// FREEZE puts it back. After the editor's playback the controllers it drove go back where they stood.
std::vector<std::string> s_groupNames;
u32 groupId(const std::string& name) {
    const auto it = std::find(s_groupNames.begin(), s_groupNames.end(), name);
    if (it != s_groupNames.end()) return sg::kGroupIds + u32(it - s_groupNames.begin()) + 1;
    if (name.empty() || s_groupNames.size() >= 4096) return 0;
    s_groupNames.push_back(name);
    return sg::kGroupIds + u32(s_groupNames.size());
}
std::string groupName(u32 id) {
    return sg::groupRow(id) && id - sg::kGroupIds <= s_groupNames.size() ? s_groupNames[id - sg::kGroupIds - 1] : std::string();
}
// the placed ids an event's id works on: a GROUP row's members, else itself
std::vector<u32> idsOf(u32 id) {
    if (!sg::groupRow(id)) return {id};
    std::vector<groupctl::Spot> spots;
    groupctl::members(groupName(id), spots);
    std::vector<u32> out;
    for (const groupctl::Spot& m : spots) out.push_back(m.id);
    return out;
}
// an id's object (a GROUP row: its first member there)
u32 firstObject(u32 id) {
    for (const u32 m : idsOf(id))
        if (const u32 obj = worldspawn::objectOfId(m)) return obj;
    return 0;
}
struct Driven {
    std::string name;
    double pos[3], rot[9];
};
std::vector<Driven> s_driven;  // the controllers this playback drove, where they stood first
std::vector<u32> s_moveHeld;   // members their own MOVE has now (let go of their group meanwhile)
u32 s_eventKey = 0;        // the last key given to a graph event (scene_graph.h Event::key)

int findCut(int n) {
    for (size_t i = 0; i < s_cuts.size(); i++)
        if (s_cuts[i].n == n) return int(i);
    return -1;
}
Cut* cutOf(int n) {
    const int i = findCut(n);
    return i < 0 ? nullptr : &s_cuts[size_t(i)];
}
int nextNumber() {
    int n = 0;
    for (const Cut& k : s_cuts) n = std::max(n, k.n);
    return n + 1;
}
Cut& newCut() {
    Cut k;
    k.n = nextNumber();
    s_cuts.push_back(std::move(k));
    return s_cuts.back();
}
std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(u8(ch)));
    return s;
}
// a music name the game has (music.name), else 0
const r2const::Song* songNamed(const std::string& name) {
    for (const r2const::Song& s : r2const::kSongs)
        if (name == s.name) return &s;
    return nullptr;
}

cam::Pose poseOf(const Cam& c) {
    cam::Pose p;
    p.pos[0] = c.x, p.pos[1] = c.y, p.pos[2] = c.z;
    p.yaw = c.yaw, p.pitch = c.pitch, p.fov = c.fov;
    return p;
}
Cam camOf(const cam::Pose& p, double roll) {
    return Cam{p.pos[0], p.pos[1], p.pos[2], p.yaw, p.pitch, roll, p.fov};
}
bool samePose(const cam::Pose& p, const Cam& c) {
    const auto same = [](double a, double b) { return std::fabs(a - b) < 0.01; };
    return same(p.pos[0], c.x) && same(p.pos[1], c.y) && same(p.pos[2], c.z) && same(p.yaw, c.yaw) && same(p.pitch, c.pitch) &&
           same(p.fov, c.fov);
}

// ---- poses: the object matrix +0x84 (rows right, up, nose) and place +0xA8 <-> Pose --------------------------------
double det3(const float m[9]) {
    return double(m[0]) * (double(m[4]) * m[8] - double(m[5]) * m[7]) - double(m[1]) * (double(m[3]) * m[8] - double(m[5]) * m[6]) +
           double(m[2]) * (double(m[3]) * m[7] - double(m[4]) * m[6]);
}
// a rotation's quaternion (row-major m, rows unit length). A mirrored matrix (determinant < 0) is made proper first by
// turning its first row round; putAt turns it back for an object whose own matrix is mirrored.
void quatOf(const float in[9], float q[4]) {
    float m[9];
    std::copy(in, in + 9, m);
    if (det3(m) < 0)
        for (int i = 0; i < 3; i++) m[i] = -m[i];
    const double tr = double(m[0]) + m[4] + m[8];
    double x, y, z, w;
    if (tr > 0) {
        const double k = std::sqrt(tr + 1.0) * 2;
        w = 0.25 * k, x = (m[7] - m[5]) / k, y = (m[2] - m[6]) / k, z = (m[3] - m[1]) / k;
    } else if (m[0] > m[4] && m[0] > m[8]) {
        const double k = std::sqrt(1.0 + m[0] - m[4] - m[8]) * 2;
        w = (m[7] - m[5]) / k, x = 0.25 * k, y = (m[1] + m[3]) / k, z = (m[2] + m[6]) / k;
    } else if (m[4] > m[8]) {
        const double k = std::sqrt(1.0 + m[4] - m[0] - m[8]) * 2;
        w = (m[2] - m[6]) / k, x = (m[1] + m[3]) / k, y = 0.25 * k, z = (m[5] + m[7]) / k;
    } else {
        const double k = std::sqrt(1.0 + m[8] - m[0] - m[4]) * 2;
        w = (m[3] - m[1]) / k, x = (m[2] + m[6]) / k, y = (m[5] + m[7]) / k, z = 0.25 * k;
    }
    const double n = std::sqrt(x * x + y * y + z * z + w * w);
    q[0] = float(x / n), q[1] = float(y / n), q[2] = float(z / n), q[3] = float(w / n);
}
void rotOf(const float q[4], float m[9]) {
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    m[0] = float(1 - 2 * (y * y + z * z)), m[1] = float(2 * (x * y - z * w)), m[2] = float(2 * (x * z + y * w));
    m[3] = float(2 * (x * y + z * w)), m[4] = float(1 - 2 * (x * x + z * z)), m[5] = float(2 * (y * z - x * w));
    m[6] = float(2 * (x * z - y * w)), m[7] = float(2 * (y * z + x * w)), m[8] = float(1 - 2 * (x * x + y * y));
}
// an object's pose now (its rows made unit length: a world.scale size is not part of it)
Pose poseNow(u32 obj) {
    Pose p;
    float m[9];
    for (u32 r = 0; r < 3; r++) {
        double len = 0;
        for (u32 i = 0; i < 3; i++) len += double(pkf(obj + 0x84 + 12 * r + 4 * i)) * pkf(obj + 0x84 + 12 * r + 4 * i);
        len = std::sqrt(len);
        for (u32 i = 0; i < 3; i++) m[3 * r + i] = float(len > 1e-6 ? pkf(obj + 0x84 + 12 * r + 4 * i) / len : (r == i ? 1.0 : 0.0));
    }
    quatOf(m, p.q);
    for (u32 i = 0; i < 3; i++) p.pos[i] = pkf(obj + 0xA8 + 4 * i);
    return p;
}
// puts obj at p (world_spawn.cpp setPose: its own size kept, its pin, draw pose and collision follow)
void putAt(u32 obj, const Pose& p) {
    float now[9], m[9];
    for (u32 i = 0; i < 9; i++) now[i] = pkf(obj + 0x84 + 4 * i);
    rotOf(p.q, m);
    if (det3(now) < 0)
        for (int i = 0; i < 3; i++) m[i] = -m[i];
    worldspawn::setPose(obj, p.pos, m);
}
Pose mix(const Pose& a, const Pose& b, double k) {  // (normalised lerp: samples are 1/30 s apart)
    Pose p;
    for (int i = 0; i < 3; i++) p.pos[i] = float(a.pos[i] + (b.pos[i] - a.pos[i]) * k);
    double dot = 0;
    for (int i = 0; i < 4; i++) dot += double(a.q[i]) * b.q[i];
    const double sgn = dot < 0 ? -1.0 : 1.0;
    double q[4], n = 0;
    for (int i = 0; i < 4; i++) q[i] = a.q[i] + (sgn * b.q[i] - a.q[i]) * k, n += q[i] * q[i];
    n = std::sqrt(n);
    for (int i = 0; i < 4; i++) p.q[i] = float(n > 0 ? q[i] / n : a.q[i]);
    return p;
}
double trackFrom(const Actor& a) { return a.track.empty() ? 0.0 : std::min(a.track.front().t + a.trimStart, a.track.back().t); }
double trackTo(const Actor& a) { return a.track.empty() ? 0.0 : std::max(a.track.back().t - a.trimEnd, trackFrom(a)); }
// ---- R2 SMOOTHING (2026-12-18): a take's samples filtered (cutscene_data.h Smooth) ----------------------------------
namespace {
struct Frame {  // a pose as its forward (unit), roll about it from level (radians) and place
    double p[3], f[3], roll;
};
void levelOf(const double f[3], double r0[3], double u0[3]) {  // right and up with no roll (rows right = up x forward)
    double r[3] = {f[2], 0.0, -f[0]};  // (world up x forward)
    double l = std::sqrt(r[0] * r[0] + r[2] * r[2]);
    if (l < 1e-6) r[0] = 1.0, r[2] = 0.0, l = 1.0;  // (straight up or down: any right)
    for (double& v : r) v /= l;
    std::copy(r, r + 3, r0);
    u0[0] = f[1] * r[2] - f[2] * r[1], u0[1] = f[2] * r[0] - f[0] * r[2], u0[2] = f[0] * r[1] - f[1] * r[0];
}
Frame frameOf(const PKey& k) {
    Frame o;
    float m[9];
    rotOf(k.p.q, m);
    for (int i = 0; i < 3; i++) o.p[i] = k.p.pos[i], o.f[i] = m[6 + i];
    double r0[3], u0[3];
    levelOf(o.f, r0, u0);
    const double r[3] = {m[0], m[1], m[2]};
    o.roll = std::atan2(r[0] * u0[0] + r[1] * u0[1] + r[2] * u0[2], r[0] * r0[0] + r[1] * r0[1] + r[2] * r0[2]);
    return o;
}
Pose poseOfFrame(const Frame& o) {
    Pose p;
    double r0[3], u0[3];
    levelOf(o.f, r0, u0);
    const double c = std::cos(o.roll), s = std::sin(o.roll);
    float m[9];
    for (int i = 0; i < 3; i++) {
        m[i] = float(r0[i] * c + u0[i] * s);
        m[3 + i] = float(u0[i] * c - r0[i] * s);
        m[6 + i] = float(o.f[i]);
        p.pos[i] = float(o.p[i]);
    }
    quatOf(m, p.q);
    return p;
}
double wrapPi(double a) { return std::remainder(a, 2.0 * kPi); }

std::vector<PKey> smoothTrack(const Actor& a) {
    const std::vector<PKey>& k = a.track;
    const size_t n = k.size();
    const Smooth& sm = a.smooth;
    const double from = trackFrom(a), to = trackTo(a);
    std::vector<double> t(n);
    std::vector<Frame> raw(n);
    for (size_t i = 0; i < n; i++) t[i] = k[i].t, raw[i] = frameOf(k[i]);
    for (size_t i = 1; i < n; i++) raw[i].roll = raw[i - 1].roll + wrapPi(raw[i].roll - raw[i - 1].roll);  // (unwrapped)
    const auto sigmaOf = [](double v) { return 0.5 * std::clamp(v, 0.0, 100.0) / 100.0; };  // (+-3 sigma: 1.5 s at 100)
    // a centred Gaussian over the samples' times (their spacing may vary)
    const auto gauss = [&](const std::vector<double>& x, double sg) {
        if (sg < 1e-3) return x;
        std::vector<double> y(n);
        const double R = 3.0 * sg, k2 = 1.0 / (2.0 * sg * sg);
        size_t lo = 0, hi = 0;
        for (size_t i = 0; i < n; i++) {
            while (t[i] - t[lo] > R) lo++;
            if (hi < i) hi = i;
            while (hi + 1 < n && t[hi + 1] - t[i] <= R) hi++;
            double sum = 0, ws = 0;
            for (size_t j = lo; j <= hi; j++) {
                const double d = t[j] - t[i], w = std::exp(-d * d * k2);
                sum += w * x[j], ws += w;
            }
            y[i] = ws > 0 ? sum / ws : x[i];
        }
        return y;
    };
    // how much of the filtered value a sample takes: none at the trimmed span's ends (they stay put), all a window in
    const auto ramp = [&](double ti, double width) {
        if (width < 1e-3) return 0.0;
        return std::clamp(std::min(ti - from, to - ti) / width, 0.0, 1.0);
    };
    const auto channel = [&](auto get, double sg) {
        std::vector<double> x(n);
        for (size_t i = 0; i < n; i++) x[i] = get(raw[i]);
        const std::vector<double> y = gauss(x, sg);
        for (size_t i = 0; i < n; i++) x[i] += ramp(t[i], 3.0 * sg) * (y[i] - x[i]);
        return x;
    };
    std::vector<Frame> out = raw;
    // PATH
    if (const double sg = sigmaOf(sm.path); sg >= 1e-3)
        for (int c = 0; c < 3; c++) {
            const std::vector<double> v = channel([c](const Frame& f) { return f.p[c]; }, sg);
            for (size_t i = 0; i < n; i++) out[i].p[c] = v[i];
        }
    // TURN (heading and pitch: the forward vector, made unit again)
    if (const double sg = sigmaOf(sm.turn); sg >= 1e-3) {
        std::vector<double> v[3];
        for (int c = 0; c < 3; c++) v[c] = channel([c](const Frame& f) { return f.f[c]; }, sg);
        for (size_t i = 0; i < n; i++) {
            const double l = std::sqrt(v[0][i] * v[0][i] + v[1][i] * v[1][i] + v[2][i] * v[2][i]);
            if (l > 1e-6)
                for (int c = 0; c < 3; c++) out[i].f[c] = v[c][i] / l;
        }
    }
    // ROLL MODE: AUTO banks into the turn (how fast the nose swings right: banked right, up to MAX BANK); MIX half way.
    // Eased in from the recorded roll over 0.5 s at each end
    if (sm.rollMode == 1 || sm.rollMode == 2) {
        const double maxBank = std::clamp(sm.maxBank, 0.0, 90.0) * kPi / 180.0;
        std::vector<double> bank(n, 0.0);
        for (size_t i = 0; i < n; i++) {
            const size_t a0 = i > 0 ? i - 1 : i, b0 = i + 1 < n ? i + 1 : i;
            const double dt = t[b0] - t[a0];
            if (dt <= 1e-6) continue;
            double r0[3], u0[3];
            levelOf(out[i].f, r0, u0);
            double w = 0;
            for (int c = 0; c < 3; c++) w += (out[b0].f[c] - out[a0].f[c]) / dt * r0[c];
            bank[i] = -maxBank * std::tanh(w * 180.0 / kPi / 60.0);  // (60 degrees a second: most of the bank)
        }
        bank = gauss(bank, 0.15);
        for (size_t i = 0; i < n; i++) {
            const double d = wrapPi(bank[i] - raw[i].roll) * (sm.rollMode == 2 ? 0.5 : 1.0);
            out[i].roll = raw[i].roll + ramp(t[i], 0.5) * d;
        }
    }
    // ROLL (on the recorded or the AUTO roll)
    if (const double sg = sigmaOf(sm.roll); sg >= 1e-3) {
        std::vector<double> x(n);
        for (size_t i = 0; i < n; i++) x[i] = out[i].roll;
        const std::vector<double> y = gauss(x, sg);
        for (size_t i = 0; i < n; i++) out[i].roll = x[i] + ramp(t[i], 3.0 * sg) * (y[i] - x[i]);
    }
    // SPEED: the same path, its pace evened out (the distance along it filtered; each sample takes the pose that far)
    if (const double sg = sigmaOf(sm.speed); sg >= 1e-3 && n > 2) {
        std::vector<double> s(n, 0.0);
        for (size_t i = 1; i < n; i++) {
            double d = 0;
            for (int c = 0; c < 3; c++) d += (out[i].p[c] - out[i - 1].p[c]) * (out[i].p[c] - out[i - 1].p[c]);
            s[i] = s[i - 1] + std::sqrt(d);
        }
        const std::vector<double> g = gauss(s, sg);
        std::vector<Frame> paced = out;
        size_t j = 0;
        for (size_t i = 0; i < n; i++) {
            const double want = s[i] + ramp(t[i], 3.0 * sg) * (g[i] - s[i]);
            while (j + 1 < n - 1 && s[j + 1] < want) j++;
            while (j > 0 && s[j] > want) j--;
            const double span = s[j + 1] - s[j], k = span > 1e-9 ? std::clamp((want - s[j]) / span, 0.0, 1.0) : 0.0;
            Frame& o = paced[i];
            const Frame &A = out[j], &B = out[j + 1];
            double l = 0;
            for (int c = 0; c < 3; c++) o.p[c] = A.p[c] + (B.p[c] - A.p[c]) * k, o.f[c] = A.f[c] + (B.f[c] - A.f[c]) * k, l += o.f[c] * o.f[c];
            l = std::sqrt(l);
            for (int c = 0; c < 3; c++) o.f[c] = l > 1e-9 ? o.f[c] / l : A.f[c];
            o.roll = A.roll + (B.roll - A.roll) * k;
        }
        out.swap(paced);
    }
    std::vector<PKey> keys(n);
    for (size_t i = 0; i < n; i++) {
        keys[i].t = t[i];
        // (outside the trimmed span, and at its ends: the samples as recorded)
        keys[i].p = t[i] <= from || t[i] >= to ? k[i].p : poseOfFrame(out[i]);
    }
    return keys;
}
u64 smoothSigOf(const Actor& a) {  // (FNV-1a over what the smoothed samples depend on)
    u64 h = 1469598103934665603ull;
    const auto mixIn = [&](const void* p, size_t len) {
        const u8* b = static_cast<const u8*>(p);
        for (size_t i = 0; i < len; i++) h = (h ^ b[i]) * 1099511628211ull;
    };
    const Smooth& s = a.smooth;
    const double v[8] = {s.path, s.turn, s.roll, s.speed, s.maxBank, double(s.rollMode), a.trimStart, a.trimEnd};
    mixIn(v, sizeof v);
    const size_t n = a.track.size();
    mixIn(&n, sizeof n);
    for (const size_t i : {size_t(0), n / 3, n / 2, 2 * n / 3, n - 1})
        if (i < n) mixIn(&a.track[i], sizeof(PKey));
    return h;
}
std::mutex s_smoothMu;
}  // namespace
std::shared_ptr<const std::vector<PKey>> smoothedOf(const Actor& a) {
    if (!a.smooth.on() || a.track.size() < 3) return nullptr;
    const u64 sig = smoothSigOf(a);
    std::lock_guard lk(s_smoothMu);
    if (!a.smoothed || a.smoothSig != sig) {
        a.smoothed = std::make_shared<const std::vector<PKey>>(smoothTrack(a));
        a.smoothSig = sig;
    }
    return a.smoothed;
}
bool setSmooth(Scene& s, u32 id, const Smooth& sm) {
    for (Actor& a : s.actors)
        if (a.id == id && a.track.size() > 1) {
            const auto c = [](double v) { return std::isfinite(v) ? std::clamp(v, 0.0, 100.0) : 0.0; };
            a.smooth.path = c(sm.path), a.smooth.turn = c(sm.turn), a.smooth.roll = c(sm.roll), a.smooth.speed = c(sm.speed);
            a.smooth.maxBank = std::isfinite(sm.maxBank) ? std::clamp(sm.maxBank, 5.0, 90.0) : 45.0;
            a.smooth.rollMode = std::clamp(sm.rollMode, 0, 2);
            return true;
        }
    return false;
}

// where a puppet is at t on its scene's clock (the scrub, the mini cam and playing all ask here; a trimmed track holds
// ---- KEYFRAMES (2026-12-20) -------------------------------------------------------------------------------------------
bool keyedAt(const Actor& a, double t) {
    return a.keysMode != 1 && !a.keys.empty() && t >= a.keys.front().t - 1e-6 && t <= a.keys.back().t + 1e-6;
}
namespace {
std::atomic<u32> s_editHeld{0};
bool editHeld(u32 id) { return s_editHeld && worldspawn::objectOfId(id) == s_editHeld; }
}  // namespace
void holdForEdit(u32 obj) { s_editHeld = obj; }
namespace {
// the keyed pose at t: SMOOTH segments are cubic Hermite curves (each key's slope from its neighbours, flat at the first
// and last key: eased in and out) on the position and on the rotation's quaternion (signs lined up, made unit again);
// LINEAR straight / normalised lerp; HOLD the key's pose
Pose keyPose(const std::vector<KKey>& k, double t) {
    if (t <= k.front().t) return k.front().p;
    if (t >= k.back().t) return k.back().p;
    const auto it = std::upper_bound(k.begin(), k.end(), t, [](double v, const KKey& e) { return v < e.t; });
    const size_t i = size_t(it - k.begin()) - 1;
    const KKey &a = k[i], &b = k[i + 1];
    const double dt = b.t - a.t, u = dt > 1e-9 ? (t - a.t) / dt : 1.0;
    if (a.ease == 2) return a.p;
    if (a.ease == 1) return mix(a.p, b.p, u);
    const KKey& pa = i > 0 ? k[i - 1] : a;
    const KKey& pb = i + 2 < k.size() ? k[i + 2] : b;
    // quaternions on a's side of the sphere
    float q[4][4];
    const Pose* ps[4] = {&pa.p, &a.p, &b.p, &pb.p};
    for (int j = 0; j < 4; j++) {
        double d = 0;
        for (int c = 0; c < 4; c++) d += double(ps[j]->q[c]) * a.p.q[c];
        for (int c = 0; c < 4; c++) q[j][c] = d < 0 ? -ps[j]->q[c] : ps[j]->q[c];
    }
    // slopes (per second) at a and b: flat at the first / last key, else from the neighbours
    const double ta = i > 0 ? (b.t - pa.t) : 0.0, tb = i + 2 < k.size() ? (pb.t - a.t) : 0.0;
    const double u2 = u * u, u3 = u2 * u;
    const double h00 = 2 * u3 - 3 * u2 + 1, h10 = u3 - 2 * u2 + u, h01 = -2 * u3 + 3 * u2, h11 = u3 - u2;
    const auto herm = [&](double p0, double p1, double p2, double p3) {
        const double m1 = ta > 1e-9 ? (p2 - p0) / ta * dt : 0.0, m2 = tb > 1e-9 ? (p3 - p1) / tb * dt : 0.0;
        return h00 * p1 + h10 * m1 + h01 * p2 + h11 * m2;
    };
    Pose o;
    for (int c = 0; c < 3; c++) o.pos[c] = float(herm(pa.p.pos[c], a.p.pos[c], b.p.pos[c], pb.p.pos[c]));
    double n = 0, qq[4];
    for (int c = 0; c < 4; c++) qq[c] = herm(q[0][c], q[1][c], q[2][c], q[3][c]), n += qq[c] * qq[c];
    n = std::sqrt(n);
    if (n < 1e-9) return mix(a.p, b.p, u);
    for (int c = 0; c < 4; c++) o.q[c] = float(qq[c] / n);
    return o;
}
void qMul(const double a[4], const double b[4], double o[4]) {  // (x, y, z, w)
    o[0] = a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1];
    o[1] = a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0];
    o[2] = a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3];
    o[3] = a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2];
}
void qRot(const double q[4], const double v[3], double o[3]) {  // v turned by q
    const double p[4] = {v[0], v[1], v[2], 0}, c[4] = {-q[0], -q[1], -q[2], q[3]};
    double t[4], r[4];
    qMul(q, p, t);
    qMul(t, c, r);
    o[0] = r[0], o[1] = r[1], o[2] = r[2];
}
void sortKeys(Actor& a) { std::stable_sort(a.keys.begin(), a.keys.end(), [](const KKey& x, const KKey& y) { return x.t < y.t; }); }
bool atTime(const KKey& k, const std::vector<double>& times) {
    if (times.empty()) return true;
    for (const double t : times)
        if (std::fabs(k.t - t) < 1e-3) return true;
    return false;
}
}  // namespace
const Actor* actorOf(const Scene& s, u32 id) {
    for (const Actor& a : s.actors)
        if (a.id == id) return &a;
    return nullptr;
}
void setKey(Scene& s, u32 id, double t, const Pose& p, int ease) {
    t = std::clamp(std::isfinite(t) ? t : 0.0, 0.0, kMaxLength);
    Actor* a = nullptr;
    for (Actor& x : s.actors)
        if (x.id == id) a = &x;
    if (!a) {
        Actor n;
        n.id = id, n.start = p;
        s.actors.push_back(n);
        a = &s.actors.back();
    }
    for (KKey& k : a->keys)
        if (std::fabs(k.t - t) < 1e-3) {
            k.p = p;
            if (ease >= 0) k.ease = std::clamp(ease, 0, 2);
            logf("cutscene", "#%u: key at %.2f s replaced", id, t);
            return;
        }
    if (a->keys.size() >= 1000) return;
    a->keys.push_back(KKey{t, p, ease >= 0 ? std::clamp(ease, 0, 2) : 0});
    sortKeys(*a);
    logf("cutscene", "#%u: key at %.2f s (%zu keys)", id, t, a->keys.size());
}
int removeKeys(Scene& s, u32 id, const std::vector<double>& times) {
    for (Actor& a : s.actors)
        if (a.id == id) {
            const size_t was = a.keys.size();
            std::erase_if(a.keys, [&](const KKey& k) { return atTime(k, times); });
            return int(was - a.keys.size());
        }
    return 0;
}
void retimeKeys(Scene& s, u32 id, const std::vector<double>& times, double dt) {
    if (!std::isfinite(dt)) return;
    for (Actor& a : s.actors)
        if (a.id == id) {
            // (not before 0: the earliest moved key stops there)
            double lo = kMaxLength;
            for (const KKey& k : a.keys)
                if (atTime(k, times)) lo = std::min(lo, k.t);
            dt = std::max(dt, -lo);
            std::vector<KKey> moved, kept;
            for (const KKey& k : a.keys) (atTime(k, times) ? moved : kept).push_back(k);
            for (KKey& k : moved) k.t = std::clamp(k.t + dt, 0.0, kMaxLength);
            // (a moved key landing on a kept one replaces it)
            std::erase_if(kept, [&](const KKey& k) {
                return std::any_of(moved.begin(), moved.end(), [&](const KKey& m) { return std::fabs(m.t - k.t) < 1e-3; });
            });
            a.keys = kept;
            a.keys.insert(a.keys.end(), moved.begin(), moved.end());
            sortKeys(a);
        }
}
void easeKeys(Scene& s, u32 id, const std::vector<double>& times, int ease) {
    for (Actor& a : s.actors)
        if (a.id == id)
            for (KKey& k : a.keys)
                if (atTime(k, times)) k.ease = std::clamp(ease, 0, 2);
}
bool pasteKeys(Scene& dst, u32 to, std::vector<KKey> keys, int mode, bool relative, const Pose& at) {
    if (keys.empty()) return false;
    if (relative && mode != 1) {  // the whole animation moved and turned so its first key is at `at`
        // (a pose's quaternion q gives its axes as the rows of rotOf(q): the world turn T taking the first key's axes to
        //  at's is the turn of conj(qa) * q0; each key's own then becomes qk * conj(q0) * qa)
        const Pose k0 = keys.front().p;
        const double qa[4] = {at.q[0], at.q[1], at.q[2], at.q[3]}, qaC[4] = {-at.q[0], -at.q[1], -at.q[2], at.q[3]};
        const double q0[4] = {k0.q[0], k0.q[1], k0.q[2], k0.q[3]}, q0C[4] = {-k0.q[0], -k0.q[1], -k0.q[2], k0.q[3]};
        double turn[4], post[4];
        qMul(qaC, q0, turn);
        qMul(q0C, qa, post);
        for (KKey& k : keys) {
            const double d[3] = {k.p.pos[0] - k0.pos[0], k.p.pos[1] - k0.pos[1], k.p.pos[2] - k0.pos[2]};
            double r[3];
            qRot(turn, d, r);
            for (int c = 0; c < 3; c++) k.p.pos[c] = float(at.pos[c] + r[c]);
            const double q[4] = {k.p.q[0], k.p.q[1], k.p.q[2], k.p.q[3]};
            double o[4];
            qMul(q, post, o);
            const double n = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2] + o[3] * o[3]);
            for (int c = 0; c < 4; c++) k.p.q[c] = float(n > 1e-9 ? o[c] / n : q[c]);
        }
    }
    Actor* a = nullptr;
    for (Actor& x : dst.actors)
        if (x.id == to) a = &x;
    if (!a) {
        Actor n;
        n.id = to, n.start = relative || mode == 1 ? at : keys.front().p;
        dst.actors.push_back(n);
        a = &dst.actors.back();
    }
    a->keys = std::move(keys);
    a->keysMode = mode;
    sortKeys(*a);
    logf("cutscene", "#%u: %zu keys pasted (%s)", to, a->keys.size(), mode == 1 ? "on its path" : relative ? "from its own pose" : "exact");
    return true;
}
// ---- ON PATH keys (2026-12-20): offsets from the pose its take / MOVE / spot gives ------------------------------------
// A pose's q gives its axes as the rows of rotOf(q) (right, up, nose): an offset o on base b is the turn qo * qb (o's
// turn about b's own axes) and the place b.pos + o.pos along b's axes
Pose addOffset(const Pose& base, const Pose& off) {
    const double qb[4] = {base.q[0], base.q[1], base.q[2], base.q[3]}, qbC[4] = {-qb[0], -qb[1], -qb[2], qb[3]};
    const double qo[4] = {off.q[0], off.q[1], off.q[2], off.q[3]}, d[3] = {off.pos[0], off.pos[1], off.pos[2]};
    double q[4], w[3];
    qMul(qo, qb, q);
    qRot(qbC, d, w);
    const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    Pose p;
    for (int c = 0; c < 4; c++) p.q[c] = float(n > 1e-9 ? q[c] / n : qb[c]);
    for (int c = 0; c < 3; c++) p.pos[c] = float(base.pos[c] + w[c]);
    return p;
}
namespace {
// the offset taking base to full, and base back from full and its offset
Pose offsetOf(const Pose& base, const Pose& full) {
    const double qb[4] = {base.q[0], base.q[1], base.q[2], base.q[3]}, qbC[4] = {-qb[0], -qb[1], -qb[2], qb[3]};
    const double qf[4] = {full.q[0], full.q[1], full.q[2], full.q[3]};
    const double w[3] = {double(full.pos[0]) - base.pos[0], double(full.pos[1]) - base.pos[1], double(full.pos[2]) - base.pos[2]};
    double q[4], d[3];
    qMul(qf, qbC, q);
    qRot(qb, w, d);
    const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    Pose o;
    for (int c = 0; c < 4; c++) o.q[c] = float(n > 1e-9 ? q[c] / n : (c == 3 ? 1.0 : 0.0));
    for (int c = 0; c < 3; c++) o.pos[c] = float(d[c]);
    return o;
}
Pose baseOf(const Pose& full, const Pose& off) {
    const double qo[4] = {off.q[0], off.q[1], off.q[2], off.q[3]}, qoC[4] = {-qo[0], -qo[1], -qo[2], qo[3]};
    const double qf[4] = {full.q[0], full.q[1], full.q[2], full.q[3]}, d[3] = {off.pos[0], off.pos[1], off.pos[2]};
    double q[4], w[3];
    qMul(qoC, qf, q);
    const double n = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    Pose b;
    for (int c = 0; c < 4; c++) b.q[c] = float(n > 1e-9 ? q[c] / n : qf[c]);
    const double qbC[4] = {-b.q[0], -b.q[1], -b.q[2], b.q[3]};
    qRot(qbC, d, w);
    for (int c = 0; c < 3; c++) b.pos[c] = float(full.pos[c] - w[c]);
    return b;
}
// something moves placed id in s: its take, or a MOVE on it (its own row's or its group's)
bool movedIn(const Scene& s, u32 id) {
    if (const Actor* a = actorOf(s, id); a && a->track.size() > 1) return true;
    for (const sg::Event& e : s.events)
        if (e.kind == sg::Kind::Move) {
            const std::vector<u32> of = idsOf(e.id);
            if (e.id == id || std::find(of.begin(), of.end(), id) != of.end()) return true;
        }
    return false;
}
Actor& actorFor(Scene& s, u32 id, const Pose& start) {
    for (Actor& x : s.actors)
        if (x.id == id) return x;
    Actor n;
    n.id = id, n.start = start;
    s.actors.push_back(n);
    return s.actors.back();
}
}  // namespace
Pose offsetAt(const Actor& a, double t) {
    const std::vector<KKey>& k = a.keys;
    if (a.keysMode != 1 || k.empty()) return Pose{};
    const auto blend = [](const Pose& key, double u) {  // (eased: smoothstep)
        u = std::clamp(u, 0.0, 1.0);
        return mix(Pose{}, key, u * u * (3 - 2 * u));
    };
    if (t < k.front().t) {
        const double b = std::min(kKeyBlend, k.front().t);
        return b > 1e-6 ? blend(k.front().p, 1.0 - (k.front().t - t) / b) : k.front().p;
    }
    if (t > k.back().t) return blend(k.back().p, 1.0 - (t - k.back().t) / kKeyBlend);
    return keyPose(k, t);
}
void applyKeys(const Scene& s, u32 id, double t, Pose& p) {
    if (const Actor* a = actorOf(s, id); a && a->keysMode == 1 && !a->keys.empty()) p = addOffset(p, offsetAt(*a, t));
}
bool keysOnPath(Scene& s, u32 id) {
    for (Actor& a : s.actors)
        if (a.id == id) {
            if (a.keysMode < 0 || a.keys.empty()) a.keysMode = movedIn(s, id) ? 1 : 0;  // (picked by its first key)
            return a.keysMode == 1;
        }
    return movedIn(s, id);
}
void keyFromEdit(Scene& s, u32 id, double t, const Pose& before, const Pose& after, int ease) {
    const bool onPath = keysOnPath(s, id);
    Actor& a = actorFor(s, id, before);
    a.keysMode = onPath ? 1 : 0;
    if (!onPath) return setKey(s, id, t, after, ease);
    // (the base: where it was shown, its offset at t taken off; the key: after on that base)
    const Pose base = baseOf(before, offsetAt(a, t));
    if (a.keys.empty() && a.track.empty() && !activeMove(s, id, t)) a.start = base;
    setKey(s, id, t, offsetOf(base, after), ease);
}

// where a puppet is at t on its scene's clock (the scrub, the mini cam and playing all ask here; a trimmed track holds
// its trimmed ends). A smoothed take (R2) plays its smoothed samples, curved between them (Catmull-Rom). REPLACE
// KEYFRAMES win within their span (with no track they hold their first / last key outside it); ON PATH ones offset it
namespace {
Pose trackPose(const Actor& a, double t);
}
Pose poseAt(const Actor& a, double t) {
    if (a.keysMode == 1 && !a.keys.empty()) return addOffset(trackPose(a, t), offsetAt(a, t));  // (ON PATH)
    if (!a.keys.empty() && (a.track.empty() || keyedAt(a, t))) return keyPose(a.keys, t);
    return trackPose(a, t);
}
namespace {
// its take's pose at t (its start with none), keys left out
Pose trackPose(const Actor& a, double t) {
    if (a.track.empty()) return a.start;
    const std::shared_ptr<const std::vector<PKey>> sm = smoothedOf(a);
    const std::vector<PKey>& k = sm ? *sm : a.track;
    t = std::clamp(t, trackFrom(a), trackTo(a));
    if (t <= k.front().t) return k.front().p;
    if (t >= k.back().t) return k.back().p;
    const auto it = std::upper_bound(k.begin(), k.end(), t, [](double v, const PKey& e) { return v < e.t; });
    const PKey& b = *it;
    const PKey& a0 = *(it - 1);
    const double u = b.t > a0.t ? (t - a0.t) / (b.t - a0.t) : 1.0;
    Pose p = mix(a0.p, b.p, u);
    if (sm) {
        const PKey& pa = it - 1 > k.begin() ? *(it - 2) : a0;
        const PKey& pb = it + 1 < k.end() ? *(it + 1) : b;
        const double u2 = u * u, u3 = u2 * u;
        for (int i = 0; i < 3; i++) {
            const double p0 = pa.p.pos[i], p1 = a0.p.pos[i], p2 = b.p.pos[i], p3 = pb.p.pos[i];
            p.pos[i] = float(0.5 * (2 * p1 + (-p0 + p2) * u + (2 * p0 - 5 * p1 + 4 * p2 - p3) * u2 + (-p0 + 3 * p1 - 3 * p2 + p3) * u3));
        }
    }
    return p;
}
}  // namespace
bool trimTrack(Scene& s, u32 id, double start, double end) {
    for (Actor& a : s.actors)
        if (a.id == id && a.track.size() > 1) {
            const double len = a.track.back().t - a.track.front().t;
            a.trimStart = std::clamp(std::isfinite(start) ? start : 0.0, 0.0, std::max(0.0, len - 0.1));
            a.trimEnd = std::clamp(std::isfinite(end) ? end : 0.0, 0.0, std::max(0.0, len - 0.1 - a.trimStart));
            logf("cutscene", "#%u's track trimmed: %.2f s off its start, %.2f s off its end", id, a.trimStart, a.trimEnd);
            return true;
        }
    return false;
}
Pose endPose(const Actor& a) {
    if (!a.keys.empty() && a.keysMode == 1) return poseAt(a, std::max(a.keys.back().t + kKeyBlend, a.track.empty() ? 0.0 : trackTo(a)));
    if (!a.keys.empty()) return poseAt(a, std::max(a.keys.back().t, a.track.empty() ? 0.0 : trackTo(a)));
    return a.track.empty() ? a.start : poseAt(a, trackTo(a));
}
// a walker's head at t (false: none recorded)
bool headAt(const Actor& a, double t, double out[2]) {
    const std::vector<HKey>& k = a.head;
    if (k.empty()) return false;
    const auto put = [&](const HKey& e) { out[0] = e.yaw, out[1] = e.pitch; };
    if (t <= k.front().t) return put(k.front()), true;
    if (t >= k.back().t) return put(k.back()), true;
    const auto it = std::upper_bound(k.begin(), k.end(), t, [](double v, const HKey& e) { return v < e.t; });
    const HKey &b = *it, &a0 = *(it - 1);
    const double f = b.t > a0.t ? (t - a0.t) / (b.t - a0.t) : 1.0;
    out[0] = a0.yaw + (b.yaw - a0.yaw) * f, out[1] = a0.pitch + (b.pitch - a0.pitch) * f;
    return true;
}
bool moves(const Actor& a) { return !a.track.empty() || !a.head.empty() || !a.keys.empty(); }
// where a placed object was last seen by the target (2026-12-18: "I have a SD blow up, which deletes, causing the
// camera target to reset to somewhere else"): an object the target follows or a TARGET MOVE went onto that is gone
// (blown up, removed) leaves the target where it last was, not back on the scene's own spot / path
std::unordered_map<u32, std::array<double, 3>> s_targetSeen;
std::mutex s_targetSeenMu;  // (the scrub / mini cam may ask from the editor's draw)
bool targetObjectAt(u32 id, double p[3]) {
    std::lock_guard lk(s_targetSeenMu);
    if (const u32 obj = id ? worldspawn::objectOfId(id) : 0) {
        double q[3];  // (its look point: a B-wing's body where it is drawn, model_nodes.h)
        if (modelnodes::lookPoint(obj, q) && std::isfinite(q[0]) && std::isfinite(q[1]) && std::isfinite(q[2])) {
            std::copy(q, q + 3, p);
            s_targetSeen[id] = {q[0], q[1], q[2]};
            return true;
        }
    }
    const auto it = id ? s_targetSeen.find(id) : s_targetSeen.end();
    if (it == s_targetSeen.end()) return false;
    std::copy(it->second.begin(), it->second.end(), p);
    return true;
}
// where s's target is at t; false: it has none
bool targetAt(const Scene& s, double t, double out[3]) {
    const Target& g = s.target;
    if (!g.on) return false;
    std::copy(g.pos, g.pos + 3, out);
    std::vector<const sg::Event*> moves, onto;  // its TARGET MOVE bars along a path / onto an object, by start
    for (const sg::Event& e : s.events)
        if (e.kind == sg::Kind::TargetMove) (e.at ? onto : moves).push_back(&e);
    const auto byStart = [](const sg::Event* a, const sg::Event* b) { return a->t < b->t; };
    std::stable_sort(moves.begin(), moves.end(), byStart);
    std::stable_sort(onto.begin(), onto.end(), byStart);
    if (double fp[3]; g.follow && targetObjectAt(g.follow, fp)) {
        std::copy(fp, fp + 3, out);
    } else if (!moves.empty()) {
        // (2026-12-07: "only move on a specific keyframe") before the first bar at its path's start; during a bar
        // along its path, start to end; between and after the bars where the last one left it
        double p[3], dir[3];
        if (splinepath::pointAt(moves.front()->path, 0.0, p, dir)) std::copy(p, p + 3, out);
        for (const sg::Event* m : moves) {
            if (t < m->t) break;
            const double len = splinepath::pathLength(m->path, nullptr);
            if (len < 0) continue;
            double f = m->dur > 0 ? std::clamp((t - m->t) / m->dur, 0.0, 1.0) : 1.0;
            if (m->how == 0) f = f * f * (3.0 - 2.0 * f);
            if (splinepath::pointAt(m->path, len * f, p, dir)) std::copy(p, p + 3, out);
        }
    } else if (!g.path.empty()) {
        const double len = splinepath::pathLength(g.path, nullptr);
        if (len < 0) return true;
        double d;
        if (g.speed > 0) {
            d = std::min(g.speed * std::max(t, 0.0), len);
        } else {
            const double f = s.length > 0 ? std::clamp(t / s.length, 0.0, 1.0) : 0.0;
            d = len * f * f * (3.0 - 2.0 * f);  // (eased in and out)
        }
        double p[3], dir[3];
        if (splinepath::pointAt(g.path, d, p, dir)) std::copy(p, p + 3, out);
    }
    // a TARGET MOVE onto an object (2026-12-14: "target swaps to object 2, view changes, camera still follows main
    // object"): over its bar the target glides from where it was to the object, then rides with it; the last one wins
    for (const sg::Event* m : onto) {
        if (t < m->t) break;
        double p[3];
        if (!targetObjectAt(m->at, p)) continue;
        double f = m->dur > 0 ? std::clamp((t - m->t) / m->dur, 0.0, 1.0) : 1.0;
        if (m->how == 0) f = f * f * (3.0 - 2.0 * f);
        for (int i = 0; i < 3; i++) out[i] += (p[i] - out[i]) * f;
    }
    return true;
}
// c turned to look at p (degrees: yaw 0 along +z, 90 along +x; pitch up +); roll stays
void aim(Cam& c, const double p[3]) {
    const double dx = p[0] - c.x, dy = p[1] - c.y, dz = p[2] - c.z, flat = std::sqrt(dx * dx + dz * dz);
    if (flat + std::fabs(dy) < 0.01) return;
    c.yaw = std::atan2(dx, dz) * 180.0 / kPi;
    c.pitch = std::atan2(dy, flat) * 180.0 / kPi;
}
Cam trackAt(const Scene& s, double t);
// the scene camera at t: its track, else where it stands; looking at its target when it has one
Cam camAt(const Scene& s, double t) {
    Cam c = trackAt(s, t);
    if (double p[3]; targetAt(s, t, p)) aim(c, p);
    return c;
}
Cam trackAt(const Scene& s, double t) {
    if (s.camTrack.empty()) return s.cam;
    const auto put = [&](const CKey& k) {
        Cam c = s.cam;
        c.x = k.c.x, c.y = k.c.y, c.z = k.c.z, c.yaw = k.c.yaw, c.pitch = k.c.pitch, c.fov = k.c.fov;
        return c;
    };
    const std::vector<CKey>& k = s.camTrack;
    if (t <= k.front().t) return put(k.front());
    if (t >= k.back().t) return put(k.back());
    const auto it = std::upper_bound(k.begin(), k.end(), t, [](double v, const CKey& e) { return v < e.t; });
    const CKey &b = *it, &a = *(it - 1);
    const double f = b.t > a.t ? (t - a.t) / (b.t - a.t) : 1.0;
    Cam c = put(a);
    c.x += (b.c.x - a.c.x) * f, c.y += (b.c.y - a.c.y) * f, c.z += (b.c.z - a.c.z) * f;
    c.yaw += std::remainder(b.c.yaw - a.c.yaw, 360.0) * f;
    c.pitch += (b.c.pitch - a.c.pitch) * f, c.fov += (b.c.fov - a.c.fov) * f;
    return c;
}

// the free camera's shots := the edited cutscene's scenes (a level's start, its end, another cutscene picked)
void pushShots() {
    while (!cam::shots().empty())
        if (!cam::removeShot(1)) break;
    if (const Cut* k = cutOf(s_edit))
        for (const Scene& s : k->scenes) cam::addShot(poseOf(s.cam));
}
// The free camera's own keys change the shots (Shift+A adds one, Delete removes one, Ctrl+Alt+Numpad 0 / L / Ctrl +
// wheel move one): the edited cutscene's scenes follow (a new cutscene when there is none). A new shot is a new scene
// at the end; a removed one takes its scene with it (the first whose camera no longer matches); a moved one gives its
// scene the new camera.
void syncShots() {
    const std::vector<cam::Pose> shots = cam::shots();
    Cut* k = cutOf(s_edit);
    if (!k) {
        if (shots.empty()) return;
        k = &newCut();
        s_edit = k->n;
        logf("cutscene", "cutscene %d made (a scene camera was added)", k->n);
    }
    std::vector<Scene>& scenes = k->scenes;
    while (shots.size() < scenes.size()) {
        size_t i = 0;
        while (i < shots.size() && samePose(shots[i], scenes[i].cam)) i++;
        logf("cutscene", "cutscene %d: scene %zu removed (its scene camera went)", k->n, i + 1);
        scenes.erase(scenes.begin() + std::ptrdiff_t(i));
    }
    for (size_t i = 0; i < shots.size(); i++) {
        if (i < scenes.size()) {
            if (!samePose(shots[i], scenes[i].cam)) scenes[i].cam = camOf(shots[i], scenes[i].cam.roll);
            continue;
        }
        Scene s;
        s.cam = camOf(shots[i], 0.0);
        scenes.push_back(s);
        logf("cutscene", "cutscene %d: scene %zu added (a new scene camera)", k->n, scenes.size());
    }
}

// ---- files ----------------------------------------------------------------------------------------------------------
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string fileName(int n) {
    char b[40];
    snprintf(b, sizeof b, "cutscene_%02d.json", n);
    return b;
}
// <prefix>NN.json -> NN, else 0 (cutscene_NN.json; scene_NN.json: step 1's files, one scene each)
int numberOf(const std::string& file, const std::string& prefix) {
    if (file.size() <= prefix.size() + 5 || file.rfind(prefix, 0) != 0 || file.substr(file.size() - 5) != ".json") return 0;
    const std::string digits = file.substr(prefix.size(), file.size() - prefix.size() - 5);
    if (digits.size() > 4 || !std::all_of(digits.begin(), digits.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
        return 0;
    return std::max(0, std::stoi(digits));
}
json readJson(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return json::parse(ss.str(), nullptr, false);
}

// a colour 0xRRGGBB as the files write it ("#rrggbb"); def when missing or not one
u32 colourIn(const json& j, const char* key, u32 def) {
    if (!j.contains(key) || !j[key].is_string()) return def;
    const std::string v = j[key].get<std::string>();
    if (v.size() != 7 || v[0] != '#' || !std::all_of(v.begin() + 1, v.end(), [](char ch) { return std::isxdigit(u8(ch)) != 0; })) return def;
    return u32(std::stoul(v.substr(1), nullptr, 16));
}
// CAM PATH / CAM CHASE look (sg::Event::look) in the file and Lua; lookOf: -1 not one of its kind's
const char* lookName(sg::Kind k, int look) {
    return look == 2 ? "ahead" : look == 1 ? "target" : k == sg::Kind::CamChase ? "object" : "target";
}
int lookOf(sg::Kind k, const std::string& n) {
    if (n == "ahead") return 2;
    if (n == "target") return k == sg::Kind::CamChase ? 1 : 0;
    if (n == "object" && k == sg::Kind::CamChase) return 0;
    return -1;
}
std::string hexOf(u32 c) {
    char b[8];
    std::snprintf(b, sizeof b, "#%06X", c & 0xFFFFFFu);
    return b;
}
double num(const json& j, const char* key, double def, double lo, double hi) {
    if (!j.contains(key) || !j[key].is_number()) return def;
    const double v = j[key].get<double>();
    return std::isfinite(v) ? std::clamp(v, lo, hi) : def;
}
// a SPIN's angles from its file entry: "flip" / "roll" / "turn" degrees, all at once (2026-12-10: "the spin/roll
// cant be combined"); the first SPIN's files kept "degrees" about one axis, "how" ("flip", "roll", "turn")
void spinIn(const json& e, sg::Event& ev) {
    if (e.contains("degrees")) {
        const std::string how = e.contains("how") && e["how"].is_string() ? e["how"].get<std::string>() : "flip";
        ev.spin[0] = ev.spin[1] = ev.spin[2] = 0.0;
        ev.spin[how == "roll" ? 1 : how == "turn" ? 2 : 0] = num(e, "degrees", 180.0, -1440.0, 1440.0);
    }
    const char* keys[3] = {"flip", "roll", "turn"};
    if (e.contains("flip") || e.contains("roll") || e.contains("turn"))
        for (int a = 0; a < 3; a++) ev.spin[a] = num(e, keys[a], 0.0, -1440.0, 1440.0);
}
Scene sceneFromJson(const json& j) {
    Scene s;
    s.file = j;
    s.length = num(j, "length", s.length, kMinLength, kMaxLength);
    s.fadeIn = num(j, "fade_in", s.fadeIn, 0.0, kMaxFade);
    s.fadeOut = num(j, "fade_out", s.fadeOut, 0.0, kMaxFade);
    s.gap = num(j, "gap", s.gap, 0.0, kMaxGap);
    if (j.contains("music") && j["music"].is_string()) {
        const std::string m = j["music"].get<std::string>();
        if (m == "keep" || m == "none" || songNamed(m)) s.music = m;
    }
    if (j.contains("letterbox") && j["letterbox"].is_boolean()) s.letterbox = j["letterbox"].get<bool>();
    if (j.contains("world") && j["world"].is_string()) s.freeze = j["world"].get<std::string>() == "freeze";
    if (j.contains("start") && j["start"].is_string()) s.reset = j["start"].get<std::string>() == "reset";
    s.handheld = num(j, "handheld", 0.0, 0.0, 3.0);
    s.pilots.clear();  // PILOT IN COCKPIT: placed ids, a flight group by its name
    if (j.contains("pilots") && j["pilots"].is_array())
        for (const json& v : j["pilots"]) {
            const u32 id = v.is_number_unsigned() ? u32(v.get<u64>()) : v.is_string() ? groupId(v.get<std::string>()) : 0u;
            if (id && std::find(s.pilots.begin(), s.pilots.end(), id) == s.pilots.end()) s.pilots.push_back(id);
        }
    if (j.contains("camera") && j["camera"].is_object()) {
        const json& c = j["camera"];
        s.cam.x = num(c, "x", 0, -1e7, 1e7), s.cam.y = num(c, "y", 0, -1e7, 1e7), s.cam.z = num(c, "z", 0, -1e7, 1e7);
        s.cam.yaw = num(c, "yaw", 0, -3600, 3600), s.cam.pitch = num(c, "pitch", 0, -90, 90), s.cam.roll = num(c, "roll", 0, -180, 180);
        s.cam.fov = num(c, "fov", 0, 0, 170);
    }
    // its target: {pos = [x, y, z], path, speed, follow}
    if (j.contains("target") && j["target"].is_object()) {
        const json& g = j["target"];
        s.target.on = true;
        if (g.contains("pos") && g["pos"].is_array() && g["pos"].size() >= 3)
            for (size_t i = 0; i < 3; i++)
                if (g["pos"][i].is_number() && std::isfinite(g["pos"][i].get<double>())) s.target.pos[i] = g["pos"][i].get<double>();
        if (g.contains("path") && g["path"].is_string()) s.target.path = g["path"].get<std::string>();
        s.target.speed = num(g, "speed", 0.0, 0.0, 100000.0);
        if (g.contains("follow") && g["follow"].is_number_unsigned()) s.target.follow = g["follow"].get<u32>();
    }
    // its flight groups: {name, pos = [x, y, z], rot = [9: rows right, up, nose]}
    if (j.contains("groups") && j["groups"].is_array())
        for (const json& g : j["groups"]) {
            if (!g.is_object() || !g.contains("name") || !g["name"].is_string() || s.groups.size() >= 32) continue;
            GroupStart gs;
            gs.name = g["name"].get<std::string>();
            for (const auto& [key, out, n] : {std::tuple<const char*, double*, size_t>{"pos", gs.pos, 3}, {"rot", gs.rot, 9}})
                if (g.contains(key) && g[key].is_array() && g[key].size() == n)
                    for (size_t i = 0; i < n; i++)
                        if (g[key][i].is_number() && std::isfinite(g[key][i].get<double>())) out[i] = g[key][i].get<double>();
            if (!gs.name.empty()) s.groups.push_back(gs);
        }
    // its puppets: {id, start = [x, y, z, qx, qy, qz, qw], track = [[t, x, y, z, qx, qy, qz, qw], ...]}
    const auto pose = [](const json& a, size_t at, Pose& p) {
        if (!a.is_array() || a.size() < at + 7) return false;
        for (size_t i = 0; i < 7; i++)
            if (!a[at + i].is_number() || !std::isfinite(a[at + i].get<double>())) return false;
        for (size_t i = 0; i < 3; i++) p.pos[i] = a[at + i].get<float>();
        for (size_t i = 0; i < 4; i++) p.q[i] = a[at + 3 + i].get<float>();
        return true;
    };
    if (j.contains("puppets") && j["puppets"].is_array())
        for (const json& a : j["puppets"]) {
            if (!a.is_object() || !a.contains("id") || !a["id"].is_number_unsigned()) continue;
            Actor act;
            act.id = a["id"].get<u32>();
            if (a.contains("start")) pose(a["start"], 0, act.start);
            if (a.contains("track") && a["track"].is_array())
                for (const json& k : a["track"]) {
                    PKey key{};
                    if (!k.is_array() || k.empty() || !k[0].is_number() || !pose(k, 1, key.p)) continue;
                    key.t = std::clamp(k[0].get<double>(), 0.0, kMaxLength);
                    if (act.track.empty() || key.t >= act.track.back().t) act.track.push_back(key);
                }
            act.trimStart = num(a, "trim_start", 0.0, 0.0, kMaxLength);
            act.trimEnd = num(a, "trim_end", 0.0, 0.0, kMaxLength);
            if (a.contains("smooth") && a["smooth"].is_object()) {  // (R2 SMOOTHING: missing = off)
                const json& o = a["smooth"];
                Smooth sm;
                sm.path = num(o, "path", 0.0, 0.0, 100.0), sm.turn = num(o, "turn", 0.0, 0.0, 100.0);
                sm.roll = num(o, "roll", 0.0, 0.0, 100.0), sm.speed = num(o, "speed", 0.0, 0.0, 100.0);
                sm.maxBank = num(o, "max_bank", 45.0, 5.0, 90.0);
                const std::string mode = o.contains("roll_mode") && o["roll_mode"].is_string() ? o["roll_mode"].get<std::string>() : "";
                sm.rollMode = mode == "auto" ? 1 : mode == "mix" ? 2 : 0;
                act.smooth = sm;
            }
            if (a.contains("keys") && a["keys"].is_array())  // KEYFRAMES: [{t, pos [3], rot [4], ease}]
                for (const json& k : a["keys"]) {
                    if (!k.is_object() || !k.contains("pos") || !k.contains("rot") || !k["pos"].is_array() || !k["rot"].is_array() ||
                        k["pos"].size() != 3 || k["rot"].size() != 4)
                        continue;
                    KKey key;
                    key.t = num(k, "t", 0.0, 0.0, kMaxLength);
                    bool ok = true;
                    for (size_t i = 0; i < 3; i++) ok = ok && k["pos"][i].is_number(), key.p.pos[i] = ok ? k["pos"][i].get<float>() : 0.f;
                    for (size_t i = 0; i < 4; i++) ok = ok && k["rot"][i].is_number(), key.p.q[i] = ok ? k["rot"][i].get<float>() : 0.f;
                    const std::string ease = k.contains("ease") && k["ease"].is_string() ? k["ease"].get<std::string>() : "";
                    key.ease = ease == "linear" ? 1 : ease == "hold" ? 2 : 0;
                    if (ok && act.keys.size() < 1000) act.keys.push_back(key);
                }
            std::stable_sort(act.keys.begin(), act.keys.end(), [](const KKey& x, const KKey& y) { return x.t < y.t; });
            if (const std::string km = a.contains("keys_mode") && a["keys_mode"].is_string() ? a["keys_mode"].get<std::string>() : "";
                !act.keys.empty())
                act.keysMode = km == "add" ? 1 : 0;  // (none: REPLACE, as the files before ON PATH)
            if (a.contains("head") && a["head"].is_array())  // [[t, yaw, pitch], ...]
                for (const json& k : a["head"]) {
                    if (!k.is_array() || k.size() < 3 || !k[0].is_number() || !k[1].is_number() || !k[2].is_number()) continue;
                    const HKey key{std::clamp(k[0].get<double>(), 0.0, kMaxLength), k[1].get<double>(), k[2].get<double>()};
                    if (std::isfinite(key.yaw) && std::isfinite(key.pitch) && (act.head.empty() || key.t >= act.head.back().t))
                        act.head.push_back(key);
                }
            s.actors.push_back(std::move(act));
        }
    // the camera's track: [[t, x, y, z, yaw, pitch, fov], ...]
    if (j.contains("camera_track") && j["camera_track"].is_array())
        for (const json& k : j["camera_track"]) {
            if (!k.is_array() || k.size() < 7) continue;
            bool ok = true;
            for (size_t i = 0; i < 7; i++) ok = ok && k[i].is_number() && std::isfinite(k[i].get<double>());
            if (!ok) continue;
            CKey key{k[0].get<double>(), {k[1].get<double>(), k[2].get<double>(), k[3].get<double>(), k[4].get<double>(),
                                          k[5].get<double>(), k[6].get<double>()}};
            if (s.camTrack.empty() || key.t >= s.camTrack.back().t) s.camTrack.push_back(key);
        }
    // the scene graph's events: [{t, type, id, path, speed, dur, at, how, rate}, ...] (scene_graph.h)
    if (j.contains("events") && j["events"].is_array())
        for (const json& e : j["events"]) {
            sg::Event ev;
            if (!e.is_object()) continue;
            if (!e.contains("type") || !e["type"].is_string() || !sg::kindOf(e["type"].get<std::string>(), ev.kind)) {
                s.otherEvents.push_back(e);
                continue;
            }
            if (s.events.size() >= kMaxEvents) continue;
            if (sg::noObject(ev.kind)) {
                ev.id = sg::ownRow(ev.kind);
                if (e.contains("ease") && e["ease"].is_boolean()) ev.how = e["ease"].get<bool>() ? 0 : 1;
            } else if (e.contains("group") && e["group"].is_string()) {
                if (!(ev.id = groupId(e["group"].get<std::string>()))) continue;
            } else {
                if (!e.contains("id") || !e["id"].is_number_unsigned()) continue;
                ev.id = e["id"].get<u32>();
            }
            ev.t = num(e, "t", 0.0, 0.0, kMaxLength);
            ev.dur = num(e, "dur", 1.0, 0.1, kMaxLength);
            ev.speed = num(e, "speed", 0.0, 0.0, 20000.0);
            ev.rate = num(e, "rate", 6.0, 0.5, 30.0);
            ev.take = e.contains("take") && e["take"].is_boolean() && e["take"].get<bool>();
            if (e.contains("path") && e["path"].is_string()) ev.path = e["path"].get<std::string>();
            if (e.contains("at") && e["at"].is_number_unsigned()) ev.at = e["at"].get<u32>();
            if (e.contains("at_group") && e["at_group"].is_string()) ev.at = groupId(e["at_group"].get<std::string>());
            if (e.contains("how") && e["how"].is_string()) sg::howOf(ev.kind, e["how"].get<std::string>(), ev.how);
            if (ev.kind == sg::Kind::Spawn) {
                if (e.contains("unit") && e["unit"].is_number_unsigned()) ev.unit = e["unit"].get<u32>();
                ev.count = int(num(e, "count", 1.0, 1.0, 12.0));
                if (e.contains("pos") && e["pos"].is_array() && e["pos"].size() >= 3)
                    for (size_t i = 0; i < 3; i++)
                        if (e["pos"][i].is_number() && std::isfinite(e["pos"][i].get<double>())) ev.pos[i] = e["pos"][i].get<double>();
                ev.yaw = num(e, "yaw", 0.0, -3600.0, 3600.0);
                ev.ride = e.contains("ride") && e["ride"].is_boolean() && e["ride"].get<bool>();
                if (!ev.unit || ev.id <= sg::kSpawnIds) continue;
            }
            if (ev.kind == sg::Kind::Text) {
                if (e.contains("text") && e["text"].is_string()) ev.text = e["text"].get<std::string>();
                if (e.contains("speaker") && e["speaker"].is_string()) ev.speaker = e["speaker"].get<std::string>();
                ev.colour = colourIn(e, "colour", ev.colour);
                ev.speakerColour = colourIn(e, "speaker_colour", ev.speakerColour);
                ev.size = num(e, "size", ev.size, 0.5, 4.0);
                ev.fade = num(e, "fade", ev.fade, 0.0, 3.0);
            }
            if (ev.kind == sg::Kind::Cut) ev.shot = int(num(e, "shot", 0.0, 0.0, 999.0));
            if (ev.kind == sg::Kind::PlayCut) ev.shot = int(num(e, "cutscene", 0.0, 0.0, 999.0));
            if (ev.kind == sg::Kind::Wave && e.contains("wave") && e["wave"].is_string()) ev.text = e["wave"].get<std::string>();
            if (ev.kind == sg::Kind::Call && e.contains("call") && e["call"].is_string()) ev.text = e["call"].get<std::string>();
            if (ev.kind == sg::Kind::Action) {  // (2026-12-15: an action script's name, its options line)
                if (e.contains("action") && e["action"].is_string()) ev.text = e["action"].get<std::string>();
                if (e.contains("options") && e["options"].is_string()) ev.opts = e["options"].get<std::string>();
            }
            if (ev.kind == sg::Kind::Objective) {  // (the pause screen's: its number, words, how = shown / done / hidden)
                ev.shot = int(num(e, "objective", 1.0, 1.0, double(level::kObjectives)));
                if (e.contains("text") && e["text"].is_string()) ev.text = e["text"].get<std::string>();
            }
            if (ev.kind == sg::Kind::Music) {  // (the mission graph's: a music name, its fade in)
                if (e.contains("song") && e["song"].is_string()) ev.text = e["song"].get<std::string>();
                ev.fade = num(e, "fade", 0.5, 0.0, 5.0);
            }
            if (ev.kind == sg::Kind::Shake) ev.strength = num(e, "strength", ev.how == 2 ? 1.0 : ev.strength, 0.1, 15.0);
            if (ev.kind == sg::Kind::Zoom) {  // (2026-12-14: fov, or fit + at (0: the TARGET FOLLOW object); neither: BACK)
                ev.fov = num(e, "fov", 0.0, 0.0, 120.0);
                ev.fit = num(e, "fit", 0.0, 0.0, 1.0);
                ev.look = e.contains("turn") && e["turn"].is_boolean() && e["turn"].get<bool>() ? 1 : 0;
            }
            if (ev.kind == sg::Kind::Spin) spinIn(e, ev);
            if (ev.kind == sg::Kind::Voice || ev.kind == sg::Kind::Sound) {
                ev.line = int(num(e, "line", 0.0, 0.0, 3947.0));
                ev.volume = int(num(e, "volume", 64.0, 0.0, 127.0));
            }
            if (ev.action() && e.contains("height") && e["height"].is_number() && std::isfinite(e["height"].get<double>()))
                ev.height = std::clamp(e["height"].get<double>(), -100000.0, 100000.0);
            if (ev.kind == sg::Kind::CamChase) {
                if (e.contains("follow") && e["follow"].is_number_unsigned()) ev.at = e["follow"].get<u32>();
                if (e.contains("follow_group") && e["follow_group"].is_string()) ev.at = groupId(e["follow_group"].get<std::string>());
                if (e.contains("offset") && e["offset"].is_array() && e["offset"].size() == 3)
                    for (size_t i = 0; i < 3; i++)
                        if (e["offset"][i].is_number() && std::isfinite(e["offset"][i].get<double>())) ev.off[i] = e["offset"][i].get<double>();
                ev.smooth = num(e, "smooth", ev.smooth, 0.0, 1.0);
                if (!ev.at) continue;
            }
            if ((ev.kind == sg::Kind::CamPath || ev.kind == sg::Kind::CamChase) && e.contains("look") && e["look"].is_string())
                if (const int l = lookOf(ev.kind, e["look"].get<std::string>()); l >= 0) ev.look = l;
            if ((ev.kind == sg::Kind::Move || ev.kind == sg::Kind::TargetMove || ev.kind == sg::Kind::CamPath) && ev.path.empty() &&
                !(ev.kind == sg::Kind::TargetMove && ev.at))
                continue;
            ev.key = ++s_eventKey;
            s.events.push_back(ev);
        }
    return s;
}
json sceneToJson(const Scene& s) {
    const auto r2 = [](double v) { return std::round(v * 100.0) / 100.0; };
    json j = s.file.is_object() ? s.file : json::object();
    j.erase("scene");  // (step 1's files: the number is the scene's place now)
    j["length"] = r2(s.length);
    j["fade_in"] = r2(s.fadeIn);
    j["fade_out"] = r2(s.fadeOut);
    j["gap"] = r2(s.gap);
    j["music"] = s.music;
    j["letterbox"] = s.letterbox;
    j["world"] = s.freeze ? "freeze" : "run";
    j["start"] = s.reset ? "reset" : "continue";
    if (s.handheld > 0.0) j["handheld"] = r2(s.handheld);
    else j.erase("handheld");
    json pilots = json::array();
    for (const u32 id : s.pilots) {
        if (!sg::groupRow(id)) pilots.push_back(id);
        else if (const std::string g = groupName(id); !g.empty()) pilots.push_back(g);
    }
    if (!pilots.empty()) j["pilots"] = pilots;  // (none, the default: not written)
    else j.erase("pilots");
    json c = j.contains("camera") && j["camera"].is_object() ? j["camera"] : json::object();
    c["x"] = r2(s.cam.x), c["y"] = r2(s.cam.y), c["z"] = r2(s.cam.z);
    c["yaw"] = r2(s.cam.yaw), c["pitch"] = r2(s.cam.pitch), c["roll"] = r2(s.cam.roll), c["fov"] = r2(s.cam.fov);
    j["camera"] = c;
    if (s.target.on) {
        json g = json::object();
        g["pos"] = json::array({r2(s.target.pos[0]), r2(s.target.pos[1]), r2(s.target.pos[2])});
        g["path"] = s.target.path;
        g["speed"] = r2(s.target.speed);
        g["follow"] = s.target.follow;
        j["target"] = g;
    } else {
        j.erase("target");
    }
    const auto r3 = [](double v) { return std::round(v * 1000.0) / 1000.0; };
    const auto r5 = [](double v) { return std::round(v * 100000.0) / 100000.0; };
    if (s.groups.empty()) {
        j.erase("groups");
    } else {
        json list = json::array();
        for (const GroupStart& g : s.groups) {
            json rot = json::array();
            for (const double v : g.rot) rot.push_back(r5(v));
            list.push_back({{"name", g.name}, {"pos", {r2(g.pos[0]), r2(g.pos[1]), r2(g.pos[2])}}, {"rot", rot}});
        }
        j["groups"] = list;
    }
    const auto pose = [&](json& a, const Pose& p) {
        for (int i = 0; i < 3; i++) a.push_back(r2(p.pos[i]));
        for (int i = 0; i < 4; i++) a.push_back(r5(p.q[i]));
    };
    if (s.actors.empty()) {
        j.erase("puppets");
    } else {
        json list = json::array();
        for (const Actor& a : s.actors) {
            json e = json::object(), start = json::array(), track = json::array();
            e["id"] = a.id;
            pose(start, a.start);
            e["start"] = start;
            for (const PKey& k : a.track) {
                json row = json::array({r3(k.t)});
                pose(row, k.p);
                track.push_back(row);
            }
            e["track"] = track;
            if (a.trimStart > 0) e["trim_start"] = r3(a.trimStart);
            if (a.trimEnd > 0) e["trim_end"] = r3(a.trimEnd);
            if (a.smooth.on())
                e["smooth"] = json{{"path", r2(a.smooth.path)}, {"turn", r2(a.smooth.turn)}, {"roll", r2(a.smooth.roll)},
                                   {"speed", r2(a.smooth.speed)}, {"max_bank", r2(a.smooth.maxBank)},
                                   {"roll_mode", a.smooth.rollMode == 1 ? "auto" : a.smooth.rollMode == 2 ? "mix" : "recorded"}};
            if (!a.keys.empty()) {
                json keys = json::array();
                for (const KKey& k : a.keys)
                    keys.push_back(json{{"t", r3(k.t)},
                                        {"pos", json::array({r2(k.p.pos[0]), r2(k.p.pos[1]), r2(k.p.pos[2])})},
                                        {"rot", json::array({r3(k.p.q[0]), r3(k.p.q[1]), r3(k.p.q[2]), r3(k.p.q[3])})},
                                        {"ease", k.ease == 1 ? "linear" : k.ease == 2 ? "hold" : "smooth"}});
                e["keys"] = keys;
                e["keys_mode"] = a.keysMode == 1 ? "add" : "replace";
            }
            if (!a.head.empty()) {
                json head = json::array();
                for (const HKey& k : a.head) head.push_back(json::array({r3(k.t), r2(k.yaw), r2(k.pitch)}));
                e["head"] = head;
            }
            list.push_back(e);
        }
        j["puppets"] = list;
    }
    if (s.camTrack.empty()) {
        j.erase("camera_track");
    } else {
        json track = json::array();
        for (const CKey& k : s.camTrack)
            track.push_back(json::array({r3(k.t), r2(k.c.x), r2(k.c.y), r2(k.c.z), r2(k.c.yaw), r2(k.c.pitch), r2(k.c.fov)}));
        j["camera_track"] = track;
    }
    if (s.events.empty() && s.otherEvents.empty()) {
        j.erase("events");
    } else {
        json list = json::array();
        for (const sg::Event& e : s.events) {
            json o = json::object();
            o["t"] = r2(e.t);
            o["type"] = sg::kindName(e.kind);
            if (e.kind == sg::Kind::TargetMove) {
                if (e.at) o["at"] = e.at;  // (onto an object)
                else o["path"] = e.path;
                o["ease"] = e.how == 0;
            }
            else if (sg::groupRow(e.id)) o["group"] = groupName(e.id);
            else if (!sg::noObject(e.kind)) o["id"] = e.id;
            if (e.kind == sg::Kind::Spawn) {
                o["unit"] = e.unit;
                if (e.count > 1) o["count"] = e.count;
                if (e.path.empty()) o["pos"] = json::array({r2(e.pos[0]), r2(e.pos[1]), r2(e.pos[2])}), o["yaw"] = r2(e.yaw);
                else o["path"] = e.path, o["ride"] = e.ride, o["speed"] = r2(e.speed);
            }
            if (e.kind == sg::Kind::Text) {
                o["text"] = e.text;
                if (!e.speaker.empty()) o["speaker"] = e.speaker, o["speaker_colour"] = hexOf(e.speakerColour);
                o["colour"] = hexOf(e.colour);
                o["size"] = r2(e.size);
                o["fade"] = r2(e.fade);
            }
            if (e.kind == sg::Kind::Cut) o["shot"] = e.shot;
            if (e.kind == sg::Kind::PlayCut) o["cutscene"] = e.shot;
            if (e.kind == sg::Kind::Wave) o["wave"] = e.text;
            if (e.kind == sg::Kind::Call) o["call"] = e.text;
            if (e.kind == sg::Kind::Action) {
                o["action"] = e.text;
                if (!e.opts.empty()) o["options"] = e.opts;
                if (sg::groupRow(e.at)) o["at_group"] = groupName(e.at);
                else if (e.at) o["at"] = e.at;
            }
            if (e.kind == sg::Kind::Objective) {
                o["objective"] = e.shot;
                if (!e.text.empty()) o["text"] = e.text;
            }
            if (e.kind == sg::Kind::Music) o["song"] = e.text, o["fade"] = r2(e.fade);
            if (e.kind == sg::Kind::Shake) o["strength"] = r2(e.strength);
            if (e.kind == sg::Kind::Zoom) {
                if (e.fit > 0) o["fit"] = r2(e.fit);
                else if (e.fov > 0) o["fov"] = r2(e.fov);
                if (e.fit > 0 && e.at) o["at"] = e.at;
                if (e.fit > 0 && e.look == 1) o["turn"] = true;
                o["ease"] = e.how == 0;
            }
            if (e.kind == sg::Kind::Spin) o["flip"] = r2(e.spin[0]), o["roll"] = r2(e.spin[1]), o["turn"] = r2(e.spin[2]);
            if (e.kind == sg::Kind::Voice) o["line"] = e.line;
            if (e.kind == sg::Kind::Sound) o["line"] = e.line, o["volume"] = e.volume;
            if (e.kind == sg::Kind::CamPath) o["path"] = e.path, o["ease"] = e.how == 0, o["look"] = lookName(e.kind, e.look);
            if (e.kind == sg::Kind::CamChase) {
                if (sg::groupRow(e.at)) o["follow_group"] = groupName(e.at);
                else o["follow"] = e.at;
                o["offset"] = json::array({r2(e.off[0]), r2(e.off[1]), r2(e.off[2])});
                o["smooth"] = r2(e.smooth);
                o["look"] = lookName(e.kind, e.look);
            }
            if (e.kind == sg::Kind::Move) o["path"] = e.path, o["speed"] = r2(e.speed);
            if (e.action() && !e.path.empty()) o["path"] = e.path;
            if (e.action() && std::isfinite(e.height)) o["height"] = r2(e.height);
            if (e.bar()) o["dur"] = r2(e.dur);
            if (e.kind == sg::Kind::Fire) {
                o["rate"] = r2(e.rate);
                if (e.take) o["take"] = true;
                if (sg::groupRow(e.at)) o["at_group"] = groupName(e.at);
                else if (e.at) o["at"] = e.at;
            }
            if (const char* how = sg::howName(e.kind, e.how)) o["how"] = how;
            list.push_back(o);
        }
        for (const json& o : s.otherEvents) list.push_back(o);
        j["events"] = list;
    }
    return j;
}
Cut cutFromJson(const json& j, int n) {
    Cut k;
    k.n = n;
    k.file = j;
    k.file.erase("scenes");
    if (j.contains("name") && j["name"].is_string()) k.name = j["name"].get<std::string>().substr(0, kMaxName);
    if (j.contains("entrance") && j["entrance"].is_boolean()) k.entrance = j["entrance"].get<bool>();
    if (j.contains("scenes") && j["scenes"].is_array())
        for (const json& s : j["scenes"])
            if (s.is_object()) k.scenes.push_back(sceneFromJson(s));
    return k;
}
json cutToJson(const Cut& k) {
    json j = k.file.is_object() ? k.file : json::object();
    j["cutscene"] = k.n;
    j["name"] = k.name;
    j["entrance"] = k.entrance;
    json scenes = json::array();
    for (const Scene& s : k.scenes) scenes.push_back(sceneToJson(s));
    j["scenes"] = std::move(scenes);
    return j;
}

// ---- the player -----------------------------------------------------------------------------------------------------
Run s_run;
std::vector<Step> s_request;  // cutscene.play*: started on the next frame
bool s_stopRequest = false;   // cutscene.stop
// the music after a cutscene, for the next frame (needs the game's registers): paused by a scene, it resumes
bool s_musicResume = false;
double s_clockStep = 0;
// the poses the playing scene gave its puppets / MOVE objects this frame (game thread): held after the objects' update
// (keepPosed). 2026-12-20: a take ship "still jerks a bit in the live play this or cutscene player", smooth in the
// scrub: logged frame by frame, the game moved it ~1.8 units and turned it 1-2.5 degrees between our pose and the draw
// every frame (its AI / speed step during ObjectListUpdate, after the cutscene's frame), a wobble the scrub (a held
// world) never had
struct Posed {
    u32 obj, vt;
    Pose p;
};
std::vector<Posed> s_posed;
void posed(u32 obj, const Pose& p) {
    if (s_run.phase != Phase::Scene || walker::isWalker(obj)) return;  // (a walker walks its own legs: as it was)
    for (Posed& h : s_posed)
        if (h.obj == obj) return void(h.p = p);
    s_posed.push_back({obj, pk32(obj + 0x80), p});
}
// how fast the scene is flying each of them (units a second, from its poses of the last two frames; a MOVE, a take and
// KEYFRAMES alike): what one that dies flies on with (objectDestroyed). Kept a moment after its last pose: a BOOM
// stops the poses a frame or two before the game's Damage runs
struct Flown {
    u32 obj, vt;
    float pos[3];
    double vel[3] = {0, 0, 0};
    int unposed = 0;  // frames since its last pose
    bool flies = false;  // fliesOn, asked while it lives (a dying object has no class any more)
};
bool fliesOn(u32 obj);
bool dead(u32 obj);
std::vector<Flown> s_flown;
double s_posedStep = 0;  // the clock step that led to s_posed's poses
void noteFlown() {       // (once a frame, before s_posed starts over)
    for (Flown& f : s_flown) f.unposed++;
    for (const Posed& h : s_posed) {
        const auto it = std::find_if(s_flown.begin(), s_flown.end(), [&](const Flown& f) { return f.obj == h.obj; });
        if (it == s_flown.end() || it->vt != h.vt) {
            if (it != s_flown.end()) s_flown.erase(it);
            s_flown.push_back({h.obj, h.vt, {h.p.pos[0], h.p.pos[1], h.p.pos[2]}});
            continue;
        }
        if (s_posedStep > 1e-4) {
            double v[3], l = 0;
            for (int i = 0; i < 3; i++) v[i] = (double(h.p.pos[i]) - it->pos[i]) / s_posedStep, l += v[i] * v[i];
            if (it->unposed == 1 && std::sqrt(l) < 3000.0) std::copy(v, v + 3, it->vel);  // (a jump at a cut is no speed)
        }
        std::copy(h.p.pos, h.p.pos + 3, it->pos);
        it->unposed = 0;
        if (!dead(h.obj)) it->flies = fliesOn(h.obj);
    }
    std::erase_if(s_flown, [](const Flown& f) { return f.unposed > 10; });
    s_posedStep = s_clockStep;
}

std::atomic<bool> s_playing{false};
// the placed ids the playing cutscene works on (its events' objects, its GROUP rows' members): 2026-12-10, a
// convoy riding its own follow paths in the intro instead of the cutscene's group MOVE
std::mutex s_usedMu;
std::vector<u32> s_usedIds;
// the placed ids a script took back from the playing cutscene (cutscene.release, 2026-12-18: a lander's DROP set off by
// the MOVE on its drop path): none of its events work on them any more until the cutscene ends
std::vector<u32> s_releasedIds;
bool released(u32 id) {
    std::lock_guard lk(s_usedMu);
    return id && std::find(s_releasedIds.begin(), s_releasedIds.end(), id) != s_releasedIds.end();
}
std::atomic<bool> s_holdPlayer{false};
std::atomic<bool> s_freeze{false};
std::atomic<u32> s_craft{0};
std::atomic<double> s_black{0.0};       // the cutscene's black while it plays
std::atomic<double> s_backFrom{0.0};    // after it: the black it ended with, gone over kBackFade
std::atomic<u64> s_backStart{0};        // (SDL ms)
std::atomic<bool> s_bars{false};        // letterbox bars wanted
std::atomic<bool> s_skip{false};        // B / START / Esc pressed while it plays
std::atomic<bool> s_stateLoaded{false}; // a save state was loaded: a playing cutscene ends on the next frame
u16 s_padWas = 0;                       // (input thread: the buttons down last poll, for presses)

// ---- REC FLIGHT (2026-12-18, plan "Cutscene flight recording" R1; cutscene.h recording): a take ------------------
enum class TakePhase { Off, Starting, Countdown, Recording, Ending };
constexpr double kCountdown = 3.0;  // seconds of 3-2-1 before the scene's clock starts
struct Take {
    TakePhase phase = TakePhase::Off;
    Step at{};                         // the scene it records in
    u32 id = 0;                        // the placed ship it records (removed from the play meanwhile)
    float rows[9] = {}, pos[3] = {};   // its pose at the take's start (rows right, up, nose; place)
    int craft = -1;                    // the player craft flown (a craftswap index) ...
    std::string variant;               // ... as this craft variant ("" none)
    int craftWas = -1;                 // the level's craft and variant, back after the take
    std::string variantWas;
    cam::Pose view{};                  // the editor camera and its selection's placed id, back after the take
    u32 selId = 0;
    u32 obj = 0;                       // the player's craft recorded
    double left = 0;                   // Countdown: seconds left
    int frames = 0;                    // Starting / Ending: frames waited
    int down = 0;                      // Recording: frames the craft hasn't been flying (state 0)
    bool back = false;                 // Ending: edit mode is back
    bool stop = false;                 // cutscene.stop_recording: ended on the next frame
    std::vector<PKey> keys;            // the samples, one a game frame, on the scene's clock
    std::vector<u32> slept;            // the objects held asleep until the countdown ends (the play woke them)
    std::vector<sg::Event> shots;      // the player's fire as FIRE events (take): A held = a LASERS bar, B = a TORPEDO
    double fireFrom = -1;              // A held since (scene time; -1 not)
    bool bWas = false;
    std::string label;                 // the ship's name (it is removed while the take runs)
    // REC PATH (2026-12-20, the PATHS panel, any editor mode): the flight becomes a new path in that group, not a
    // track. No scene plays (at.cut 0): the take's own clock; id 0: flown from the editor view, not a placed ship
    bool toPath = false;
    std::string group;
    double clock = 0;
};
Take s_take;
std::string s_lastPath;              // the path the last REC PATH take made ("" none; path.last_recorded)
// What the take draws (2026-12-20: REC "to the bottom middle of the screen, with a 'press .... to stop' and show
// the path during the flight as its being recorded"): game thread -> render thread under s_recDrawMu. A REC PATH
// take: its flown line (every 3rd sample, and where the craft is now), the nodes it would make now, and the game
// camera as drawn (to put them on the screen); every take: the key that stops it
std::mutex s_recDrawMu;
std::vector<std::array<float, 3>> s_recLine, s_recNodes;
camrig::Pose s_recCam;
bool s_recCamOk = false;
std::string s_recKey = "End";
std::atomic<bool> s_recOn{false};    // a take's Starting / Countdown / Recording
std::atomic<bool> s_recHold{false};  // its countdown holds the craft
std::atomic<u32> s_recCraft{0};      // its craft
std::atomic<int> s_recShow{0};       // render: 1-3 the countdown's number, -1 recording (REC drawn), 0 nothing
std::atomic<double> s_recT{0.0};     // render: the scene's clock while recording
std::atomic<u32> s_recPad{0};        // (input thread) the player's buttons while a take runs (its shots)
bool taking() { return s_take.phase == TakePhase::Recording; }  // the scene plays around the flying player
// UNDO TAKE: the puppet each take replaced (had: there was one), the last take of each placed id
struct Undo {
    Step at{};
    u32 id = 0;
    bool had = false;
    Actor prev;
    std::vector<sg::Event> prevShots;  // the take events it replaced
};
std::vector<Undo> s_undo;

// events and scene-clock timers (Lua)
struct Ev {
    std::string name;
    lua::Callback fn;
};
std::vector<Ev> s_events;
struct Timer {
    int cut, scene;
    double at;
    lua::Callback fn;
};
std::vector<Timer> s_timers;

template <class... A>
void emit(const char* name, A&&... args) {
    for (size_t i = 0; i < s_events.size(); i++)  // (by index: a handler may add handlers)
        if (s_events[i].name == name) {
            const lua::Callback cb = s_events[i].fn;
            lua::call(cb, args...);
        }
}

const Scene* sceneOf(const Step& st) {
    const Cut* k = cutOf(st.cut);
    return k && st.scene >= 1 && size_t(st.scene) <= k->scenes.size() ? &k->scenes[size_t(st.scene - 1)] : nullptr;
}
std::vector<Step> stepsOf(const Cut& k) {
    std::vector<Step> list;
    for (size_t i = 0; i < k.scenes.size(); i++) list.push_back({k.n, int(i + 1)});
    return list;
}

// The game's music player, block 0x7FE1A348 (7 channels of 0x80): MusicPause? 7FD4C050 (r3 1 pause, 0 resume) sets /
// clears byte [r13 - 0x4B16]; no song starts while it is set.
// A scene's song plays as an official scene's music key does (SceneMusicEvent 7FD55900 -> MissionMusicPlay?
// 7FD4D144, lua_menu.cpp missionFrame): on the mission's music channel, at once, and a song that already plays goes on.
// After the cutscene nothing changes it (Ison's intro song plays on into the flying; its script fades to the battle
// music 5 s later): in a custom level a MUSIC trigger zone does that (scripts\triggers.lua, music.set).
bool musicPaused(const Ctx& c) { return rd8(GA(0x8009628Au) /* r13-0x4B16 */) != 0; }
void musicPause(Ctx& c, bool pause, const char* why) {
    if (musicPaused(c) == pause) return;
    ::rt::control::guestCall(c, gfn::MusicPause, pause ? 1u : 0u);
    logf("cutscene", "music: %s (%s)", pause ? "paused" : "resumed", why);
}
void applyMusic(Ctx& c, const Scene& s) {
    if (s.music == "keep") return;
    if (s.music == "none") {
        musicPause(c, true, "the scene's music is none");
        s_run.musicPaused = true;
        return;
    }
    if (const r2const::Song* song = songNamed(s.music)) {
        lua::menu::queueSong(song->song);  // (missionFrame resumes paused music first)
        logf("cutscene", "music: %s with the scene (goes on if it already plays)", song->name);
    }
}

// ---- TEXT overlays (2026-12-07: "overlay text is a must", no voice lines in custom missions): the TEXT bars
// showing at the scene's clock, drawn by drawBars (render thread) with the subtitles mod's look
struct TextShown {
    std::string text, speaker;
    u32 colour = 0xFFFFFF, speakerColour = 0x78C8FF;
    float size = 1.2f, alpha = 1.f;
    int place = 0;  // 0 bottom, 1 middle, 2 top
};
std::mutex s_textMu;
std::vector<TextShown> s_texts;  // (s_textMu)
void publishTexts(const Scene* s, double t) {
    std::vector<TextShown> out;
    if (s)
        for (const sg::Event& e : s->events) {
            if (e.kind != sg::Kind::Text || t < e.t || t >= e.t + e.dur) continue;
            double a = 1.0;
            if (e.fade > 0) a = std::clamp(std::min(t - e.t, e.t + e.dur - t) / e.fade, 0.0, 1.0);
            out.push_back({e.text, e.speaker, e.colour, e.speakerColour, float(e.size), float(a), e.how});
        }
    std::lock_guard lk(s_textMu);
    s_texts.swap(out);
}
// the units SPAWN offers (the level editor's UNITS lists: cutscene.set_units)
std::vector<sg::Unit> s_units;
// the actions ACTION offers (cutscene.set_actions: the level editor gives core.actions' list)
std::vector<sg::ActionDef> s_actions;

// VOICE / SOUND (2026-12-10: "need to do the voice/sound for the graph"): the lists the graph picks from, read
// once. Voice lines: the subtitles mod's text\en.lua (mods\subtitles, either mods folder), one line per entry
//   [17]={"May the Force be with us!",1.55,"Ackbar"},     (id, words, seconds, speaker if known)
//   [2394]={"I'm hit!",0.58,"Wingman #4",tag="TAKING_DAMAGE"},     (tag: DEATH, FRIENDLY_FIRE or TAKING_DAMAGE)
// No subtitles mod: every voice line 1 - 3947 by its number (no words, speaker or length).
// Sounds: r2const::kSoundNames (game_constants.h, made by tools\gen_constants.py from debug\sounds.txt's sfx lines).
std::shared_ptr<const std::vector<sg::Line>> s_voiceList, s_soundList;
// sfx.set_name's names (id -> category, name), over kSoundNames until the mods reload
std::unordered_map<int, std::pair<std::string, std::string>> s_soundNamed;
std::shared_ptr<const std::vector<sg::Line>> soundsWithNames() {
    auto sounds = std::make_shared<std::vector<sg::Line>>();
    for (const r2const::SoundName& n : r2const::kSoundNames) sounds->push_back({n.id, 0.0, n.category, n.label});  // (by id)
    for (const auto& [id, named] : s_soundNamed) {
        auto it = std::lower_bound(sounds->begin(), sounds->end(), id, [](const sg::Line& l, int v) { return l.id < v; });
        if (it == sounds->end() || it->id != id) it = sounds->insert(it, sg::Line{id, 0.0, "", ""});
        it->who = named.first, it->text = named.second;
    }
    return sounds;
}
std::string luaString(const std::string& l, size_t& i) {  // a "..." at l[i] (i on the quote; after it on return)
    std::string out;
    for (++i; i < l.size() && l[i] != '"'; i++) {
        if (l[i] == '\\' && i + 1 < l.size()) {
            const char n = l[++i];
            out += n == 'n' ? '\n' : n == 't' ? '\t' : n;
        } else {
            out += l[i];
        }
    }
    if (i < l.size()) i++;
    return out;
}
// (2026-12-11: lines added to en.lua while the game runs show up: the file is looked at again every 2 s at most
//  and read again when it changed)
fs::path s_linesFile;
fs::file_time_type s_linesTime{};
std::chrono::steady_clock::time_point s_linesLook{};
void loadLines() {
    if (s_voiceList) {
        const auto now = std::chrono::steady_clock::now();
        if (s_linesFile.empty() || now - s_linesLook < std::chrono::seconds(2)) return;
        s_linesLook = now;
        std::error_code ec;
        const auto t = fs::last_write_time(s_linesFile, ec);
        if (ec || t == s_linesTime) return;
        logf("cutscene", "VOICE: %s changed: read again", utf8Of(s_linesFile).c_str());
    }
    auto voices = std::make_shared<std::vector<sg::Line>>();
    for (const fs::path& root : modlist::roots()) {
        std::ifstream f(root / "subtitles" / "text" / "en.lua", std::ios::binary);
        if (!f) continue;
        std::error_code ec;
        s_linesFile = root / "subtitles" / "text" / "en.lua";
        s_linesTime = fs::last_write_time(s_linesFile, ec);
        s_linesLook = std::chrono::steady_clock::now();
        for (std::string l; std::getline(f, l);) {
            sg::Line x;
            size_t i = 0;
            if (l.size() < 6 || l[0] != '[' || std::sscanf(l.c_str(), "[%d]={", &x.id) != 1) continue;
            i = l.find("={");
            if (i == std::string::npos || (i += 2) >= l.size() || l[i] != '"') continue;
            x.text = luaString(l, i);
            if (i < l.size() && l[i] == ',') x.secs = std::atof(l.c_str() + i + 1);
            if (const size_t q = l.find(",\"", i); q != std::string::npos) {
                size_t k = q + 1;
                x.who = luaString(l, k);
                i = k;
            }
            if (const size_t q = l.find(",tag=\"", i); q != std::string::npos) {
                size_t k = q + 5;
                x.tag = luaString(l, k);
            }
            if (x.id >= 1 && x.id <= 3947) voices->push_back(std::move(x));
        }
        logf("cutscene", "VOICE: %zu voice lines from %s", voices->size(), utf8Of(root / "subtitles" / "text" / "en.lua").c_str());
        // the missions that play each line (the SOUND BROWSER's MISSION filter, 2026-12-18): text\voice_levels.txt,
        // "<id> l00 l03 ..." per line
        if (std::ifstream lv(root / "subtitles" / "text" / "voice_levels.txt", std::ios::binary); lv) {
            std::unordered_map<int, u32> levels;
            for (std::string l; std::getline(lv, l);) {
                int id = 0, used = 0;
                if (l.empty() || l[0] == '#' || std::sscanf(l.c_str(), "%d%n", &id, &used) != 1) continue;
                u32 bits = 0;
                for (size_t i = size_t(used); (i = l.find('l', i)) != std::string::npos; i++)
                    if (i + 2 < l.size() && std::isdigit(static_cast<unsigned char>(l[i + 1])) && std::isdigit(static_cast<unsigned char>(l[i + 2])))
                        if (const int n = (l[i + 1] - '0') * 10 + (l[i + 2] - '0'); n < 32) bits |= 1u << n;
                levels[id] |= bits;
            }
            for (sg::Line& x : *voices)
                if (const auto it = levels.find(x.id); it != levels.end()) x.levels = it->second;
        }
        break;
    }
    std::sort(voices->begin(), voices->end(), [](const sg::Line& a, const sg::Line& b) { return a.id < b.id; });
    // (no subtitles mod: every line by its number, so a picker still lists and plays them)
    if (voices->empty())
        for (int id = 1; id <= 3947; id++) {
            sg::Line x;
            x.id = id;
            x.label = lang::text("CUTSCENE_VOICE_LINE_N", {std::to_string(id)});
            voices->push_back(std::move(x));
        }
    s_voiceList = voices, s_soundList = soundsWithNames();
}
// MUSIC's songs (id: the song, who: its kind, text: its music name, label: its title)
std::shared_ptr<const std::vector<sg::Line>> songList() {
    static std::shared_ptr<const std::vector<sg::Line>> songs;
    if (!songs) {
        auto l = std::make_shared<std::vector<sg::Line>>();
        for (const r2const::Song& sn : r2const::kSongs) {
            sg::Line x{sn.song, 0.0, sn.kind ? sn.kind : "", sn.name};
            x.label = sn.label ? sn.label : "";
            l->push_back(std::move(x));
        }
        songs = l;
    }
    return songs;
}
// a VOICE / SOUND going off: queued for the game thread's next frame (lua_voice.cpp / lua_menu.cpp play it)
void hear(const sg::Event& e) {
    if (e.kind == sg::Kind::Voice && e.line >= 1) lua::voice::queue(u32(e.line));
    if (e.kind == sg::Kind::Sound && e.line >= 0 && e.line < r2const::kSoundCount) lua::menu::queueSound(e.line, e.volume);
    if (e.kind == sg::Kind::Music)
        if (const r2const::Song* song = songNamed(e.text)) lua::menu::setSong(song->song, e.fade);
}

bool camBars(const Scene& s, const Scene& from, double t, Cam& c);

// ---- ZOOM bars and the HANDHELD sway (2026-12-14: "minor shaky handheld motion (like movies do)" and "a camera
// locked on an object (a ship), but have it also zoom in on another target (while still locked on ship 1)") --------
bool dead(u32 obj);
// an object's size for ZOOM FIT: its model's box, half its diagonal, at its scale (known ones cached; 0: not known
// (yet: modelbounds may still be reading the disc index, so it is asked again next time))
std::unordered_map<u32, double> s_radius;
double radiusOf(u32 obj) {
    if (const auto it = s_radius.find(obj); it != s_radius.end()) return it->second;
    double r = 0.0;
    if (!worldspawn::modelRadius(obj, r) || !(r > 0.5)) {
        static u32 said = 0;
        if (said != obj) said = obj, logf("cutscene", "ZOOM FIT: object %08X's model size isn't known (yet): framed as if 15 across", obj);
        return 0.0;
    }
    if (s_radius.size() > 256) s_radius.clear();
    s_radius[obj] = r;
    logf("cutscene", "ZOOM FIT: object %08X is %.0f across", obj, 2.0 * r);
    return r;
}
// the object a ZOOM FIT frames: its own (a flight group's first living fighter), else the TARGET FOLLOW object
u32 fitObject(const Scene& s, const Scene& from, const sg::Event& e) {
    const u32 id = e.at ? e.at : s.target.on && s.target.follow ? s.target.follow : from.target.on ? from.target.follow : 0;
    if (!id) return 0;
    u32 flock = 0;
    for (const u32 o : worldspawn::objectsOfId(id, &flock))
        if (o != flock && !dead(o)) return o;
    return worldspawn::objectOfId(id);
}
// the fov a ZOOM bar goes to, seen from c (base: the scene camera's own; a FIT with nothing to frame: `was`)
double zoomTo(const Scene& s, const Scene& from, const sg::Event& e, const Cam& c, double base, double was) {
    if (e.fit > 0) {
        const u32 obj = fitObject(s, from, e);
        if (!obj) return was;
        double q[3];
        if (!modelnodes::lookPoint(obj, q)) return was;
        const double d = std::sqrt(std::pow(q[0] - c.x, 2.0) + std::pow(q[1] - c.y, 2.0) + std::pow(q[2] - c.z, 2.0));
        if (!std::isfinite(d) || d < 1.0) return was;
        double r = radiusOf(obj);
        if (r <= 0.0) r = 7.5;
        return std::clamp(2.0 * std::atan(r / (d * e.fit)) * 180.0 / kPi, 1.0, 120.0);
    }
    return e.fov > 0 ? e.fov : base;
}
// the camera's fov at t: the scene camera's own (base), moved by the ZOOM bars started by t (the last one started
// wins; each goes from where the one before left it; after its end it holds). Eased in tan(fov / 2), so a zoom reads
// even on screen
double zoomAt(const Scene& s, const Scene& from, double t, const Cam& c, double base) {
    std::vector<const sg::Event*> bars;
    for (const sg::Event& e : s.events)
        if (e.kind == sg::Kind::Zoom && e.t <= t) bars.push_back(&e);
    if (bars.empty()) return base;
    std::stable_sort(bars.begin(), bars.end(), [](const sg::Event* a, const sg::Event* b) { return a->t < b->t; });
    const auto lt = [](double fov) { return std::log(std::tan(std::clamp(fov, 1.0, 170.0) * kPi / 360.0)); };
    double was = base;  // (where each bar starts: the one before it at its start)
    double fov = base;
    for (size_t i = 0; i < bars.size(); i++) {
        const sg::Event& e = *bars[i];
        const double until = i + 1 < bars.size() ? bars[i + 1]->t : t;  // (this bar's last moment that counts)
        double f = e.dur > 0 ? std::clamp((until - e.t) / e.dur, 0.0, 1.0) : 1.0;
        if (e.how == 0) f = f * f * (3.0 - 2.0 * f);
        const double to = zoomTo(s, from, e, c, base, was);
        fov = std::atan(std::exp(lt(was) + (lt(to) - lt(was)) * f)) * 360.0 / kPi;
        was = fov;
    }
    return fov;
}
// where the camera looks at t after the ZOOM bars' turns (TURN TO IT, 2026-12-14: "look at the chase, but then only
// turn and look at the zoom target"): from its own look (the scene camera, CAM PATH / CHASE) each bar started by t
// swings it over the bar (eased as its zoom): a FIT with TURN to its object (and keeps it on it, as it moves), ZOOM
// BACK to its own look, any other zoom leaves it as it was. The camera's place is untouched
void turnAt(const Scene& s, const Scene& from, double t, Cam& c) {
    std::vector<const sg::Event*> bars;
    bool any = false;
    for (const sg::Event& e : s.events)
        if (e.kind == sg::Kind::Zoom && e.t <= t) bars.push_back(&e), any = any || (e.fit > 0 && e.look == 1);
    if (!any) return;
    std::stable_sort(bars.begin(), bars.end(), [](const sg::Event* a, const sg::Event* b) { return a->t < b->t; });
    const double ownYaw = c.yaw, ownPitch = c.pitch;
    double yaw = ownYaw, pitch = ownPitch;
    for (size_t i = 0; i < bars.size(); i++) {
        const sg::Event& e = *bars[i];
        double toYaw = yaw, toPitch = pitch;
        if (e.fit > 0 && e.look == 1) {
            const u32 obj = fitObject(s, from, e);
            if (!obj) continue;
            Cam a = c;
            double p[3];
            if (!modelnodes::lookPoint(obj, p) || !std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
            aim(a, p);
            toYaw = a.yaw, toPitch = a.pitch;
        } else if (e.fit <= 0 && e.fov <= 0) {
            toYaw = ownYaw, toPitch = ownPitch;
        } else {
            continue;
        }
        const double until = i + 1 < bars.size() ? bars[i + 1]->t : t;
        double f = e.dur > 0 ? std::clamp((until - e.t) / e.dur, 0.0, 1.0) : 1.0;
        if (e.how == 0) f = f * f * (3.0 - 2.0 * f);
        yaw += std::remainder(toYaw - yaw, 360.0) * f;
        pitch += (toPitch - pitch) * f;
    }
    c.yaw = yaw, c.pitch = pitch;
}
// a smooth wander in -1 .. 1 (layered slow sines: a hand's drift, breathing, a little tremor); seed picks the axis
double wander(double t, double seed) {
    constexpr double k2Pi = 2.0 * kPi;
    return 0.50 * std::sin(k2Pi * 0.23 * t + seed) + 0.28 * std::sin(k2Pi * 0.57 * t + 1.7 * seed + 0.9) +
           0.15 * std::sin(k2Pi * 1.31 * t + 2.3 * seed + 2.1) + 0.07 * std::sin(k2Pi * 2.9 * t + 3.1 * seed + 0.4);
}
// how much the camera sways at t: the scene's HANDHELD plus its HANDHELD bars (each eased in and out over 0.5 s)
double handheldAt(const Scene& s, double t) {
    double k = s.handheld;
    for (const sg::Event& e : s.events) {
        if (e.kind != sg::Kind::Shake || e.how != 2 || t < e.t || t >= e.t + e.dur) continue;
        const double edge = std::min({1.0, (t - e.t) / 0.5, (e.t + e.dur - t) / 0.5});
        k += e.strength * std::max(edge, 0.0);
    }
    return k;
}

// The view at t: the scene's camera, or from the last CUT on another scene's (its own target, track and fov; the
// scene's clock goes on), moved by the CAM PATH / CHASE bars (camBars), zoomed by the ZOOM bars, shaken by the SHAKE
// bars over it and swayed by HANDHELD (the scene's and its bars': on the scene's clock, so the scrub, the mini camera,
// a RENDER and every play show the same sway)
// the scene shown last (viewAt: playing, the scrub, the mini camera): its PILOT IN COCKPIT ids (scenePilots)
std::mutex s_viewPilotsMu;
std::vector<u32> s_viewPilots;
Cam viewAt(int cutN, const Scene& s, double t) {
    {
        std::lock_guard lk(s_viewPilotsMu);
        if (s_viewPilots != s.pilots) s_viewPilots = s.pilots;
    }
    const sg::Event* cut = nullptr;
    for (const sg::Event& e : s.events)
        if (e.kind == sg::Kind::Cut && e.t <= t && (!cut || e.t >= cut->t)) cut = &e;
    const Scene* from = &s;
    if (const Cut* k = cut ? cutOf(cutN) : nullptr; k && cut->shot >= 1 && size_t(cut->shot) <= k->scenes.size())
        from = &k->scenes[size_t(cut->shot - 1)];
    Cam c = camAt(*from, t);
    camBars(s, *from, t, c);
    turnAt(s, *from, t, c);
    const double base = c.fov > 0.5 ? c.fov : camrig::gameFov();
    const double fov = zoomAt(s, *from, t, c, base);
    if (std::fabs(fov - base) > 1e-3) c.fov = fov;
    for (const sg::Event& e : s.events) {
        if (e.kind != sg::Kind::Shake || e.how == 2 || t < e.t || t >= e.t + e.dur) continue;
        const double k = e.strength * (e.how == 1 && e.dur > 0 ? 1.0 - (t - e.t) / e.dur : 1.0);
        c.yaw += k * (0.6 * std::sin(t * 23.1 + 1.3) + 0.4 * std::sin(t * 37.7 + 0.4));
        c.pitch += k * (0.6 * std::sin(t * 29.3 + 2.1) + 0.4 * std::sin(t * 41.9 + 3.3));
    }
    if (const double k = handheldAt(s, t); k > 0.0) {
        // zoomed in it sways a little more on screen (a long lens), but less than the full lens factor would make it
        const double lens = std::clamp(std::sqrt(fov / std::max(base, 1.0)), 0.3, 1.5);
        c.yaw += k * lens * 0.45 * wander(t, 0.0);
        c.pitch += k * lens * 0.35 * wander(t + 17.3, 1.9);
        c.sway = k * 0.6 * wander(t + 41.7, 3.7);
        c.x += k * 0.5 * wander(t + 5.1, 4.4), c.y += k * 0.5 * wander(t + 9.7, 5.3), c.z += k * 0.5 * wander(t + 13.3, 6.1);
    }
    return c;
}
void showCamera(int cutN, const Scene& s, double t) {
    if (taking()) return;  // (a REC FLIGHT take: the chase camera stays)
    const Cam c = viewAt(cutN, s, t);
    if (!camrig::holds(kRig)) camrig::take(kRig);
    camrig::Pose p = camrig::fromAngles(c.x, c.y, c.z, c.yaw, c.pitch, c.fov);
    if (c.sway != 0.0) camrig::addRoll(p, c.sway);
    camrig::setPose(kRig, p);
}
// a puppet's ground speed at t on its track (world units a second; a walker's legs walk at it)
double groundSpeed(const Actor& a, double t) {
    constexpr double h = 0.1;
    const Pose p0 = poseAt(a, t - h), p1 = poseAt(a, t + h);
    const double dx = double(p1.pos[0]) - p0.pos[0], dz = double(p1.pos[2]) - p0.pos[2];
    return std::sqrt(dx * dx + dz * dz) / (2 * h);
}
bool groundUnit(u32 obj);
void walkPace(u32 obj, const Pose& p, double v);
// one puppet where its track has it at t. A walker is no puppet (its update would not run: it slid
// 2026-12-07): placed, and walked at its track's speed with its recorded head (walker::script); anything else is held
// as a puppet (world_spawn.cpp, next frame), a ground unit (an AT-AT) paced at its track's speed (walkPace)
void playActor(const Actor& a, u32 obj, double t) {
    const bool walker = walker::isWalker(obj);
    if (walker == worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, !walker);
    const Pose p = poseAt(a, t);
    putAt(obj, p);
    posed(obj, p);
    double head[2];
    if (walker) walker::script(obj, groundSpeed(a, t), headAt(a, t, head) ? head : nullptr);
    else if (groundUnit(obj)) walkPace(obj, p, groundSpeed(a, t));
}
// a puppet with nothing recorded is no puppet: it starts the scene at its start and then runs as everything else does
// (2026-12-07: everything awake; only recorded puppets follow their tracks)
void letRun(const Actor& a, u32 obj, bool entering) {
    if (worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);
    if (entering) putAt(obj, a.start);
}
// ---- the scene graph's events (scene_graph.h; 2026-12-07) -----------------------------------------------------
// The MOVE an object follows at t: the last one started by then (nullptr: none yet). It overrides the object's
// recorded track while it is on.
const sg::Event* activeMove(const Scene& s, u32 id, double t) {
    const sg::Event* m = nullptr;
    for (const sg::Event& e : s.events)
        if (e.kind == sg::Kind::Move && e.id == id && e.t <= t && (!m || e.t >= m->t)) m = &e;
    return m;
}
// A BOOM went off for it by t: it no longer follows its recorded track or a MOVE (2026-12-07: the destroyed
// AT-ST's legs, a separate object then, still walked its path)
bool boomed(const Scene& s, u32 id, double t) {
    return std::any_of(s.events.begin(), s.events.end(), [&](const sg::Event& e) { return e.kind == sg::Kind::Boom && e.id == id && e.t <= t; });
}
// objects that died while this playback runs (any death: shot down too): never moved again in it
std::vector<u32> s_dead;
bool dead(u32 obj) { return std::find(s_dead.begin(), s_dead.end(), obj) != s_dead.end(); }
// a LAND / TAKE OFF / DROP of id started in [from, t]: the unit's own move has it (a MOVE before it, its track, stop)
bool ownMove(const Scene& s, u32 id, double from, double t) {
    return std::any_of(s.events.begin(), s.events.end(), [&](const sg::Event& e) { return e.action() && e.id == id && e.t >= from && e.t <= t; });
}
// ---- SPIN (2026-12-10: Ison's debris "flies straight over the camera, then approx. 1 or 2s later it flips
// around"): the SPIN bars of id (its own, or its GROUP row's) started by t: p turned about its own axes by how far they
// have gone (eased in and out over each bar; all of a finished one), in time order. false: none started.
bool spinned(const Scene& s, u32 id, double t) {
    return std::any_of(s.events.begin(), s.events.end(), [&](const sg::Event& e) {
        if (e.kind != sg::Kind::Spin || e.t > t) return false;
        const std::vector<u32> of = idsOf(e.id);
        return std::find(of.begin(), of.end(), id) != of.end();
    });
}
void spinPose(const Scene& s, u32 id, double t, Pose& p) {
    std::vector<const sg::Event*> bars;
    for (const sg::Event& e : s.events)
        if (const std::vector<u32> of = idsOf(e.id); e.kind == sg::Kind::Spin && e.t <= t && std::find(of.begin(), of.end(), id) != of.end())
            bars.push_back(&e);
    if (bars.empty()) return;
    std::stable_sort(bars.begin(), bars.end(), [](const sg::Event* a, const sg::Event* b) { return a->t < b->t; });
    float m[9];
    rotOf(p.q, m);
    for (const sg::Event* e : bars) {
        // its three angles as one turn about the axis they make together (local x right = FLIP nose down, y up =
        // TURN nose right, z nose = ROLL right side up: each right-handed, as the single-axis SPIN was), eased
        const double w[3] = {e->spin[0], e->spin[2], e->spin[1]};
        const double deg = std::sqrt(w[0] * w[0] + w[1] * w[1] + w[2] * w[2]);
        if (deg < 1e-6) continue;
        const double u[3] = {w[0] / deg, w[1] / deg, w[2] / deg};
        const double k = e->dur > 0 ? std::clamp((t - e->t) / e->dur, 0.0, 1.0) : 1.0;
        const double a = deg * (k * k * (3.0 - 2.0 * k)) * kPi / 180.0, c = std::cos(a), sn = std::sin(a);
        double R[3][3];  // Rodrigues: R = c I + sn [u]x + (1 - c) u uT
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) R[i][j] = (i == j ? c : 0.0) + (1.0 - c) * u[i] * u[j];
        R[0][1] -= sn * u[2], R[0][2] += sn * u[1], R[1][0] += sn * u[2], R[1][2] -= sn * u[0], R[2][0] -= sn * u[1], R[2][1] += sn * u[0];
        // new row i (right, up, nose) = sum over j of (R e_i)_j old row j
        float n[9];
        for (int i = 0; i < 3; i++)
            for (int x = 0; x < 3; x++) n[i * 3 + x] = float(R[0][i] * m[x] + R[1][i] * m[3 + x] + R[2][i] * m[6 + x]);
        std::copy(n, n + 9, m);
    }
    quatOf(m, p.q);
}

// a HYPERSPACE IN (its own or its GROUP row's) has id at t: it waits for it or comes in (its bar not over yet)
bool hyperHolds(const Scene& s, u32 id, double t) {
    return std::any_of(s.events.begin(), s.events.end(), [&](const sg::Event& e) {
        if (e.kind != sg::Kind::Hyper || t >= e.t + e.dur) return false;
        const std::vector<u32> of = idsOf(e.id);
        return std::find(of.begin(), of.end(), id) != of.end();
    });
}
// the scene's puppets at t on its clock (a MOVE object follows its path instead: placeMoves; one a HYPERSPACE IN
// holds: placeHypers, 2026-12-10: it let them go here and held them there every frame, pinned / unpinned)
void placeActors(const Scene& s, double t, bool entering) {
    for (const Actor& a : s.actors)
        if (const u32 obj = worldspawn::objectOfId(a.id); obj && !control::find(obj) && obj != s_editHeld && (!activeMove(s, a.id, t) || keyedAt(a, t))) {
            if (hyperHolds(s, a.id, t)) {
                if (entering) putAt(obj, a.start);  // (its spot: where it comes in)
                continue;
            }
            // (its flight group's MOVE has it: on its spot, not back at its start at a cut, 2026-12-10 "they jump
            //  forward between cutscene cuts")
            if (const std::string g = groupctl::groupOf(a.id); !g.empty() && activeMove(s, groupId(g), t)) continue;
            if (dead(obj) || boomed(s, a.id, t) || ownMove(s, a.id, -1.0, t)) {  // (destroyed: falls as it dies; LAND ...: its own)
                if (worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);
                continue;
            }
            if (moves(a)) playActor(a, obj, t);
            else letRun(a, obj, entering);
        }
}

bool groundUnit(u32 obj) { return walker::isWalker(obj) || objects::classGroup(track::objectClass(obj)) == "ground"; }
// a fighter: it flies on past the end of its MOVE (movePose)
bool fliesOn(u32 obj) { return !groundUnit(obj) && objects::classGroup(track::objectClass(obj)) == "starship"; }
// a MOVE's speed along its path (speed 0: a ground unit's own walk speed, anything else 200 a second, as path.follow)
double moveSpeed(const sg::Event& e, u32 obj) {
    if (e.speed > 0) return e.speed;
    return obj && groundUnit(obj) ? std::max(objects::walkSpeed(obj), 1.0) : 200.0;
}
double yawOf(const double d[3]) { return std::atan2(d[0], d[2]) * 180.0 / kPi; }
// a ground unit that isn't one of walker.cpp's (an AT-AT, a tank) held as a puppet on its MOVE: its velocity along its
// nose at v (0: stands). Its class's CutsceneUpdate (cutscene flag 0x20) makes its speed from it and plays the walk /
// drive clip at that pace, as spline_path.cpp's ground riders (2026-12-08: "something broke with the at-at, it was
// animating before, now it just slides on the path": putAt alone left it 0, standing)
void walkPace(u32 obj, const Pose& p, double v) {
    float m[9];
    rotOf(p.q, m);
    const double l = std::hypot(double(m[6]), double(m[8]));
    const double k = l > 1e-6 ? v / l : 0.0;
    wrf(obj + 0xB4, m[6] * k), wrf(obj + 0xB8, 0.0), wrf(obj + 0xBC, m[8] * k);
}
// Such a unit is held the way spline_path.cpp's ground ride holds it (which walks it right: 2026-12-08 20:02,
// speed 4 "the perfect animation walk cycle"): awake, the cutscene flag 0x20 set by hand. Not world_spawn's puppet:
// that also tells the object it is bound to a scene (vt +0x44 OnScene?), which the ride never does (round 3: with
// it the AT-AT slid at the same velocity). Let go (flag and velocity cleared) at the cutscene's or the scrub's end.
std::vector<std::pair<u32, u32>> s_paced;  // object, its vtable then
constexpr u32 kSceneFlag = 0x20;
void holdPaced(u32 obj) {
    if (worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);  // (was one: the ride's way from now)
    if (worldspawn::asleep(obj)) worldspawn::setAsleep(obj, false);
    wr32(obj, pk32(obj) | kSceneFlag);
    if (std::none_of(s_paced.begin(), s_paced.end(), [&](const auto& v) { return v.first == obj; }))
        s_paced.push_back({obj, pk32(obj + 0x80)}), logf("cutscene", "object %08X (ground) paced as a path ride (flag 0x20)", obj);
}
void releasePaced() {
    for (const auto& [obj, vt] : s_paced)
        if (guestPtr(obj) && pk32(obj + 0x80) == vt && !(pk32(obj) & 2u)) {
            wr32(obj, pk32(obj) & ~kSceneFlag);
            for (const u32 o : {0xB4u, 0xB8u, 0xBCu}) wrf(obj + o, 0.0);
        }
    s_paced.clear();
}
// (once a second while a MOVE paces one: what its update sees; 2026-12-08: the AT-AT slid)
u64 s_paceSaid = 0;
void sayPace(u32 obj, double t) {
    const u64 now = tbNow();
    if (double(now - s_paceSaid) < double(kTbClock)) return;
    s_paceSaid = now;
    logf("cutscene", "%.1f s: ground %08X flags %08X (0x20 scene, 0x10 asleep), velocity %.1f %.1f %.1f, speed +0xC0 %.1f, at %.0f %.0f %.0f",
         t, obj, pk32(obj), pkf(obj + 0xB4), pkf(obj + 0xB8), pkf(obj + 0xBC), pkf(obj + 0xC0), pkf(obj + 0xA8), pkf(obj + 0xAC),
         pkf(obj + 0xB0));
}
// Where fighter k of a MOVE's object is at t (k 0: the object, or a flight group's first fighter; the others follow
// it in a V, kFormation apart): on its path, nose along it, banked into its turns as path.follow banks (a ground unit:
// on the ground under the path, level). The pose holds at the end of the MOVE's length (or of an open path).
bool movePose(Ctx& c, const sg::Event& e, u32 obj, int k, double t, Pose& out) {
    const double sp = moveSpeed(e, obj);
    const int rank = (k + 1) / 2;
    const double side = k == 0 ? 0.0 : (k % 2 ? 1.0 : -1.0) * rank * kFormation;
    double d = sp * std::clamp(t - e.t, 0.0, e.dur) - rank * kFormation;
    const bool ground = groundUnit(obj);
    // a fighter (class group "starship") flies on past its MOVE: straight ahead from its path's end at the MOVE's
    // speed, not hanging in the air (2026-12-18: Vader "frozen in his spot" after a 2.1 s MOVE on a short path)
    double onward = 0.0;
    if (sp > 0 && fliesOn(obj) && t < kMaxLength) {  // (a skip's end, kMaxLength x 2: on its path's end, as before)
        const double len = splinepath::pathLength(e.path), want = sp * std::max(t - e.t, 0.0) - rank * kFormation;
        if (len > 0 && want > len) onward = want - len, d = len;
        else if (t > e.t + e.dur) d = want;
    }
    double pos[3], dir[3];
    if (!splinepath::pointAt(e.path, d, pos, dir)) return false;
    if (onward > 0) {
        const double l = std::sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (l > 1e-6)
            for (int i = 0; i < 3; i++) pos[i] += dir[i] / l * onward;
    }
    double bank = 0.0;
    if (ground) {
        const double l = std::hypot(dir[0], dir[2]);
        if (l > 1e-6) dir[0] /= l, dir[2] /= l;
        else dir[0] = pkf(obj + 0x9C), dir[2] = pkf(obj + 0xA4);  // (straight up: as it faces)
        dir[1] = 0.0;
    } else {
        constexpr double h = 20.0;  // (the turn: the path's heading 20 units before and after)
        double pa[3], da[3], pb[3], db[3];
        if (splinepath::pointAt(e.path, d - h, pa, da) && splinepath::pointAt(e.path, d + h, pb, db))
            bank = std::clamp(std::remainder(yawOf(db) - yawOf(da), 360.0) / (2.0 * h / sp) * 0.35, -70.0, 70.0);
    }
    // rows right, up, nose (spline_path.cpp axesFor: positive bank = the right wing down)
    double r[3] = {dir[2], 0.0, -dir[0]};  // (world up x nose)
    double rl = std::sqrt(r[0] * r[0] + r[2] * r[2]);
    if (rl < 1e-4) r[0] = 1.0, r[2] = 0.0, rl = 1.0;
    r[0] /= rl, r[2] /= rl;
    double u[3] = {dir[1] * r[2] - dir[2] * r[1], dir[2] * r[0] - dir[0] * r[2], dir[0] * r[1] - dir[1] * r[0]};
    const double ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    for (double& v : u) v = ul > 1e-9 ? v / ul : 0.0;
    const double cb = std::cos(bank * kPi / 180.0), sb = std::sin(bank * kPi / 180.0);
    float m[9];
    for (int i = 0; i < 3; i++) {
        m[i] = float(r[i] * cb - u[i] * sb);
        m[3 + i] = float(u[i] * cb + r[i] * sb);
        m[6 + i] = float(dir[i]);
        pos[i] += r[i] * side;
    }
    // a ground unit on the ground; a flyer at least 10 over it, its speed (+0xC0, placeMoves) the MOVE's: OBJflock's
    // AiMoveCollide? 7FCE3E0C sweeps a fighter ahead by its speed and a hit is a crash (2026-12-08 20:06: the
    // TIEs broke up on a path that skimmed the ground)
    if (double gy = 0; worldspawn::groundHeight(c, pos[0], pos[2], gy)) {
        if (ground) pos[1] = gy;
        else pos[1] = std::max(pos[1], gy + 10.0);
    }
    for (int i = 0; i < 3; i++) out.pos[i] = float(pos[i]);
    quatOf(m, out.q);
    return true;
}
// a GROUP's controller on its MOVE's path d along it (rows right, up, nose: level, along the path); before its start:
// straight back from there
bool groupPoseAt(const sg::Event& e, double d, double pos[3], double rot[9]) {
    double dir[3];
    if (!splinepath::pointAt(e.path, std::max(d, 0.0), pos, dir)) return false;
    if (d < 0)
        for (int i = 0; i < 3; i++) pos[i] += dir[i] * d;
    double r[3] = {dir[2], 0.0, -dir[0]};  // (world up x nose)
    const double rl = std::hypot(r[0], r[2]);
    if (rl < 1e-4) r[0] = 1.0, r[2] = 0.0;
    else r[0] /= rl, r[2] /= rl;
    const double u[3] = {dir[1] * r[2] - dir[2] * r[1], dir[2] * r[0] - dir[0] * r[2], dir[0] * r[1] - dir[1] * r[0]};
    for (int i = 0; i < 3; i++) rot[i] = r[i], rot[3 + i] = u[i], rot[6 + i] = dir[i];
    return true;
}
// ... at t (movePose's distance)
double groupDist(const sg::Event& e, double t) { return moveSpeed(e, 0) * std::clamp(t - e.t, 0.0, e.dur); }
bool groupPose(const sg::Event& e, double t, double pos[3], double rot[9]) { return groupPoseAt(e, groupDist(e, t), pos, rot); }
// a GROUP's MOVE at t: playing (or a skip) the controller goes there and its members follow it (groupctl::frame);
// the scrub puts each member on its spot (STRICT), held as a puppet (scrubEnd puts it back)
// a controller put there by the playing cutscene (where it stood first kept: put back after it, edit mode)
void driveGroup(const std::string& name, const double pos[3], const double rot[9]) {
    if (std::none_of(s_driven.begin(), s_driven.end(), [&](const Driven& d) { return d.name == name; }))
        if (Driven d{name, {}, {}}; groupctl::pose(name, d.pos, d.rot)) s_driven.push_back(d);
    groupctl::place(name, pos, rot);
}
// A group's MOVE eases its controller from where it stood onto the path over its first second (at most half the bar),
// 2026-12-10: "they still jump a bit, my guess the difference in heights between the pre-set objects and the
// path". A MOVE carried on from the scene before (its start before this scene's: t < 0) is on its path already.
struct GroupEase {
    std::string name, path;
    double t = 0, pos[3] = {}, rot[9] = {};
};
std::vector<GroupEase> s_groupEase;
void easeGroup(const std::string& name, const sg::Event& mv, double t, double pos[3], double rot[9]) {
    const double ease = std::min(1.0, mv.dur * 0.5), u = t - mv.t;
    if (mv.t < 0 || ease <= 0 || u >= ease) return;
    auto it = std::find_if(s_groupEase.begin(), s_groupEase.end(),
                           [&](const GroupEase& g) { return g.name == name && g.t == mv.t && g.path == mv.path; });
    if (it == s_groupEase.end()) {
        GroupEase g{name, mv.path, mv.t, {}, {}};
        if (!groupctl::pose(name, g.pos, g.rot)) return;
        std::erase_if(s_groupEase, [&](const GroupEase& o) { return o.name == name; });
        s_groupEase.push_back(g);
        it = s_groupEase.end() - 1;
    }
    double k = std::clamp(u / ease, 0.0, 1.0);
    k = k * k * (3.0 - 2.0 * k);
    for (int i = 0; i < 3; i++) pos[i] = it->pos[i] + (pos[i] - it->pos[i]) * k;
    for (int i = 0; i < 9; i++) rot[i] = it->rot[i] + (rot[i] - it->rot[i]) * k;  // (groupctl::place squares the rows up)
}
void moveGroup(Ctx& c, const Scene& s, const sg::Event& mv, double t) {
    const std::string name = groupName(mv.id);
    double pos[3], rot[9];
    if (name.empty() || !groupPose(mv, t, pos, rot)) return;
    if (s_run.phase != Phase::Off) {
        easeGroup(name, mv, t, pos, rot);
        return driveGroup(name, pos, rot);
    }
    std::vector<groupctl::Spot> spots;
    bool ground = false, loose = false;
    groupctl::members(name, spots, &ground, &loose);
    const auto rowsOf = [](u32 obj, double m[9]) {
        for (u32 i = 0; i < 9; i++) m[i] = pkf(obj + 0x84 + 4 * i);
    };
    for (const groupctl::Spot& sp : spots) {
        if (const sg::Event* own = activeMove(s, sp.id, t); own && t <= own->t + own->dur) continue;  // (its own MOVE has it)
        if (const Actor* ka = actorOf(s, sp.id); ka && keyedAt(*ka, t)) continue;  // (its KEYFRAMES have it)
        // its spot is its group object's (a flight group's invisible leader, else the object): where that goes, the
        // rest of its objects (the fighters) go with it, as groupctl carries them. The leader itself stays (the
        // scrub's), so the group keeps its spots (2026-12-08: "only 1 or 2 ties move, the rest stay put").
        u32 flock = 0;
        const std::vector<u32> objs = worldspawn::objectsOfId(sp.id, &flock);
        const u32 ref = flock ? flock : (objs.empty() ? 0u : objs.front());
        if (!ref || dead(ref)) continue;
        double p1[3], m1[9], p0[3] = {pkf(ref + 0xA8), pkf(ref + 0xAC), pkf(ref + 0xB0)}, m0[9];
        rowsOf(ref, m0);
        // LOOSE: one behind the controller has its spot that far back along the path, where the controller was
        // (as groupctl's LOOSE in play, without its lag and float)
        double gp[3], gr[9], back[3] = {sp.off[0], sp.off[1], sp.off[2]};
        const double* at = pos;
        const double* rr = rot;
        if (loose && sp.off[2] < 0 && groupPoseAt(mv, groupDist(mv, t) + sp.off[2], gp, gr)) at = gp, rr = gr, back[2] = 0.0;
        for (int i = 0; i < 3; i++) p1[i] = at[i] + rr[i] * back[0] + rr[3 + i] * back[1] + rr[6 + i] * back[2];
        for (int row = 0; row < 3; row++)
            for (int i = 0; i < 3; i++)
                m1[3 * row + i] = rr[i] * sp.rot[3 * row] + rr[3 + i] * sp.rot[3 * row + 1] + rr[6 + i] * sp.rot[3 * row + 2];
        if (double gy = 0; ground && worldspawn::groundHeight(c, p1[0], p1[2], gy)) p1[1] = gy;
        // world -> the group object's frame then (m0) -> the world from its new place (m1)
        const auto carry = [&](const double v[3], double out[3]) {
            double l[3];
            for (int r = 0; r < 3; r++) l[r] = m0[3 * r] * v[0] + m0[3 * r + 1] * v[1] + m0[3 * r + 2] * v[2];
            for (int i = 0; i < 3; i++) out[i] = m1[i] * l[0] + m1[3 + i] * l[1] + m1[6 + i] * l[2];
        };
        double m1Spot[9];  // (its spot's turn; a LOOSE fighter on its own spot turns m1 for itself)
        std::copy(m1, m1 + 9, m1Spot);
        for (const u32 obj : objs) {
            if (obj == flock || obj == s_editHeld || walker::isWalker(obj) || control::find(obj) || dead(obj)) continue;
            std::copy(m1Spot, m1Spot + 9, m1);
            double mo[9], d[3], q[3], at1[3] = {p1[0], p1[1], p1[2]};
            rowsOf(obj, mo);
            for (int i = 0; i < 3; i++) d[i] = pkf(obj + 0xA8 + 4 * u32(i)) - p0[i];
            carry(d, q);
            // LOOSE, a flight group's fighter: its own spot behind the controller along the path (as groupctl flies
            // each fighter after its own spot; 2026-12-08 19:14: "not each one following loosely")
            if (double l[3], oc[3]; loose && flock) {
                for (int r = 0; r < 3; r++) l[r] = m0[3 * r] * d[0] + m0[3 * r + 1] * d[1] + m0[3 * r + 2] * d[2];
                for (int i = 0; i < 3; i++) oc[i] = sp.off[i] + sp.rot[i] * l[0] + sp.rot[3 + i] * l[1] + sp.rot[6 + i] * l[2];
                if (oc[2] < 0 && groupPoseAt(mv, groupDist(mv, t) + oc[2], gp, gr)) {
                    for (int i = 0; i < 3; i++) at1[i] = gp[i] + gr[i] * oc[0] + gr[3 + i] * oc[1], q[i] = 0.0;
                    for (int row = 0; row < 3; row++)
                        for (int i = 0; i < 3; i++)
                            m1[3 * row + i] = gr[i] * sp.rot[3 * row] + gr[3 + i] * sp.rot[3 * row + 1] + gr[6 + i] * sp.rot[3 * row + 2];
                    if (double gy = 0; ground && worldspawn::groundHeight(c, at1[0], at1[2], gy)) at1[1] = gy;
                }
            }
            float m[9];
            for (int row = 0; row < 3; row++) {
                double w[3];
                carry(mo + 3 * row, w);
                for (int i = 0; i < 3; i++) m[3 * row + i] = float(w[i]);
            }
            Pose pz;
            for (int i = 0; i < 3; i++) pz.pos[i] = float(at1[i] + q[i]);
            quatOf(m, pz.q);
            applyKeys(s, sp.id, t, pz);  // (ON PATH keys)
            if (!worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, true);
            putAt(obj, pz);
        }
    }
}
// The MOVE objects at t on the scene's clock, on their paths. hold: a walker is placed (and, live, walks at the path's
// speed while its MOVE lasts), anything else is held as a puppet (as playActor); not: only placed (a skip's end).
// A flight group's member: its own MOVE has it for the MOVE's time only (then its group again).
void placeMoves(Ctx& c, const Scene& s, double t, bool live, bool hold) {
    std::vector<u32> done;
    for (const sg::Event& e : s.events) {
        if (e.kind != sg::Kind::Move || std::find(done.begin(), done.end(), e.id) != done.end()) continue;
        done.push_back(e.id);
        if (released(e.id)) continue;  // (cutscene.release: its script has it)
        const sg::Event* mv = activeMove(s, e.id, t);
        if (sg::groupRow(e.id)) {
            if (mv) moveGroup(c, s, *mv, t);
            continue;
        }
        if (!mv || boomed(s, e.id, t) || ownMove(s, e.id, mv->t, t)) continue;
        if (const Actor* ka = actorOf(s, e.id); (ka && keyedAt(*ka, t)) || editHeld(e.id)) continue;  // (its KEYFRAMES / the editor have it now)
        const bool member = s_run.phase != Phase::Off && !groupctl::groupOf(e.id).empty();
        const bool held = std::find(s_moveHeld.begin(), s_moveHeld.end(), e.id) != s_moveHeld.end();
        if (member && t > mv->t + mv->dur) {
            if (held) {
                std::erase(s_moveHeld, e.id);
                groupctl::release(e.id, false);
                for (const u32 obj : worldspawn::objectsOfId(e.id))
                    if (worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);
            }
            continue;
        }
        if (member && !held) s_moveHeld.push_back(e.id), groupctl::release(e.id, true);
        const std::vector<u32> objs = worldspawn::objectsOfId(e.id);
        for (size_t k = 0; k < objs.size(); k++) {
            const u32 obj = objs[k];
            Pose p;
            if (obj == s_editHeld || control::find(obj) || dead(obj) || !movePose(c, *mv, obj, int(k), t, p)) continue;  // (driven: yours)
            spinPose(s, e.id, t, p);
            applyKeys(s, e.id, t, p);  // (ON PATH keys)
            const bool walker = walker::isWalker(obj), paced = !walker && groundUnit(obj);
            if (hold && paced) holdPaced(obj);
            else if (hold && walker == worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, !walker);
            putAt(obj, p);
            if (live && !paced) posed(obj, p);
            if (walker && live) walker::script(obj, t < mv->t + mv->dur ? moveSpeed(*mv, obj) : 0.0);
            else if (paced) walkPace(obj, p, live && t < mv->t + mv->dur ? moveSpeed(*mv, obj) : 0.0);
            else wrf(obj + 0xC0, live && (t < mv->t + mv->dur || fliesOn(obj)) ? moveSpeed(*mv, obj) : 0.0);  // (a flyer: see movePose)
            if (paced && live) sayPace(obj, t);
        }
    }
    // the scene's flight groups: each controller held at its start until a MOVE of its own has it
    if (s_run.phase != Phase::Off)
        for (const GroupStart& g : s.groups)
            if (!activeMove(s, groupId(g.name), t)) driveGroup(g.name, g.pos, g.rot);
}

// ON PATH keys: placed id's pose at t without its keys, as placeMoves / placeActors put it (a member a GROUP row's MOVE
// carries: not known here)
bool basePose(Ctx& c, const Scene& s, u32 id, double t, Pose& out) {
    const u32 obj = worldspawn::objectOfId(id);
    if (const sg::Event* mv = activeMove(s, id, t); mv && obj && !sg::groupRow(id)) {
        if (!movePose(c, *mv, obj, 0, t, out)) return false;
        spinPose(s, id, t, out);
        return true;
    }
    if (const std::string g = groupctl::groupOf(id); !g.empty() && activeMove(s, groupId(g), t)) return false;
    const Actor* a = actorOf(s, id);
    if (!a) return false;
    out = trackPose(*a, t);
    return true;
}
void setKeysMode(Ctx* c, Scene& s, u32 id, bool onPath) {
    for (Actor& a : s.actors)
        if (a.id == id) {
            if ((a.keysMode == 1) == onPath) return;
            if (c)  // (each key turned into the other kind at its time: it stays where it was)
                for (KKey& k : a.keys) {
                    Pose base;
                    if (!basePose(*c, s, id, k.t, base)) base = a.start;
                    k.p = onPath ? offsetOf(base, k.p) : addOffset(base, k.p);
                }
            a.keysMode = onPath ? 1 : 0;
            logf("cutscene", "#%u: keys %s", id, onPath ? "ON PATH (offsets)" : "REPLACE the path");
            return;
        }
}

// ---- the camera moving: CAM PATH / CAM CHASE bars (2026-12-08: "how do I get a camera to follow an object (or
// path, or something)") ----------------------------------------------------------------------------------------------
// The CAMERA row's bars move whichever scene camera shows (a CUT's too): the last one started by t has it; before the
// first the camera stands at its shot; after a bar's end it holds where that bar left it.
// c turned to face along d
void face(Cam& c, const double d[3]) {
    const double flat = std::hypot(d[0], d[2]);
    if (flat + std::fabs(d[1]) < 1e-9) return;
    c.yaw = std::atan2(d[0], d[2]) * 180.0 / kPi;
    c.pitch = std::atan2(d[1], flat) * 180.0 / kPi;
}
// the one a CHASE flies with at t: its place and unit rows (right, up, nose). A GROUP row: its controller (on its
// MOVE's path when it has one, so the scrub agrees); else its object (a flight group's first fighter). look: where
// the view looks at it (its look point, model_nodes.h: a B-wing's body as posed; a group: its place)
bool chaseFrame(const Scene& s, u32 id, double t, double p[3], double rows[9], double* look = nullptr) {
    if (sg::groupRow(id)) {
        const bool ok = [&] {
            if (const sg::Event* mv = activeMove(s, id, t)) return groupPose(*mv, t, p, rows);
            return groupctl::pose(groupName(id), p, rows);
        }();
        if (ok && look) std::copy(p, p + 3, look);
        return ok;
    }
    u32 flock = 0;
    const std::vector<u32> objs = worldspawn::objectsOfId(id, &flock);
    u32 obj = flock;
    for (const u32 o : objs)
        if (o != flock && !dead(o)) {
            obj = o;
            break;
        }
    if (!obj) return false;
    for (u32 i = 0; i < 3; i++) p[i] = pkf(obj + 0xA8 + 4 * i);
    for (u32 r = 0; r < 3; r++) {
        double l = 0;
        for (u32 i = 0; i < 3; i++) rows[3 * r + i] = pkf(obj + 0x84 + 12 * r + 4 * i), l += rows[3 * r + i] * rows[3 * r + i];
        l = std::sqrt(l);
        if (!std::isfinite(l) || l < 1e-6) return false;
        for (u32 i = 0; i < 3; i++) rows[3 * r + i] /= l;
    }
    if (look && !(modelnodes::lookPoint(obj, look) && std::isfinite(look[0] + look[1] + look[2]))) std::copy(p, p + 3, look);
    return std::isfinite(p[0] + p[1] + p[2]);
}
// a new CHASE (or OFFSET = WHERE MY VIEW IS NOW: all 0): its offset is where the view is now (the editor's, else the
// scene camera at its start), in the frame of the one it flies with
void chaseOffset(const Scene& s, sg::Event& e) {
    if (e.kind != sg::Kind::CamChase || e.off[0] != 0.0 || e.off[1] != 0.0 || e.off[2] != 0.0) return;
    const Cam v = cam::enabled() ? camOf(cam::view(), 0.0) : camAt(s, e.t);
    double p[3], r[9];
    if (!chaseFrame(s, e.at, e.t, p, r)) {
        e.off[0] = 0.0, e.off[1] = 40.0, e.off[2] = -150.0;  // (not there now: behind and above it)
        return;
    }
    const double d[3] = {v.x - p[0], v.y - p[1], v.z - p[2]};
    for (int k = 0; k < 3; k++) e.off[k] = r[3 * k] * d[0] + r[3 * k + 1] * d[1] + r[3 * k + 2] * d[2];
    if (std::fabs(e.off[0]) + std::fabs(e.off[1]) + std::fabs(e.off[2]) < 1.0) e.off[2] = -150.0;  // (in it: behind it)
}
// the playing scene's CHASE (game thread): its smoothed place, and the view it ended with (held after its end)
struct Chase {
    u32 key = 0;
    double t = -1.0;
    double pos[3] = {0, 0, 0};  // (from what it flies with: its offset, eased)
    bool ended = false;
    Cam end;
};
Chase s_chase;
u32 s_barSaid = 0;  // the bar the log last told of (playing)
bool camBars(const Scene& s, const Scene& from, double t, Cam& c) {
    const sg::Event* bar = nullptr;
    for (const sg::Event& e : s.events)
        if ((e.kind == sg::Kind::CamPath || e.kind == sg::Kind::CamChase) && e.t <= t && (!bar || e.t >= bar->t)) bar = &e;
    if (!bar) return false;
    if (s_run.phase != Phase::Off && s_barSaid != bar->key) {
        s_barSaid = bar->key;
        double p[3], r[9];
        const std::string who = sg::groupRow(bar->at) ? "group " + groupName(bar->at) : "object " + std::to_string(bar->at);
        if (bar->kind == sg::Kind::CamPath)
            logf("cutscene", "%.1f s: CAM PATH: the camera rides %s for %.1f s", t, bar->path.c_str(), bar->dur);
        else if (chaseFrame(s, bar->at, t, p, r))
            logf("cutscene", "%.1f s: CHASE: the camera flies with %s at (%.0f, %.0f, %.0f) from (%.0f, %.0f, %.0f) of it", t,
                 who.c_str(), p[0], p[1], p[2], bar->off[0], bar->off[1], bar->off[2]);
        else
            logf("cutscene", "%.1f s: CHASE: %s is not there", t, who.c_str());
    }
    const double end = bar->t + bar->dur, at = std::min(t, end);
    double tgt[3];
    const bool target = targetAt(from, t, tgt);
    if (bar->kind == sg::Kind::CamPath) {
        const double len = splinepath::pathLength(bar->path, nullptr);
        if (len < 0) return false;
        double f = bar->dur > 0 ? std::clamp((at - bar->t) / bar->dur, 0.0, 1.0) : 1.0;
        if (bar->how == 0) f = f * f * (3.0 - 2.0 * f);
        double p[3], d[3];
        if (!splinepath::pointAt(bar->path, len * f, p, d)) return false;
        c.x = p[0], c.y = p[1], c.z = p[2];
        if (bar->look != 2 && target) aim(c, tgt);
        else face(c, d);
        return true;
    }
    // CHASE: playing, its place eases after the spot (smooth) and its last view holds after its end; the scrub and the
    // mini camera show the spot itself
    const bool live = s_run.phase != Phase::Off;
    if (live && s_chase.key != bar->key) s_chase = Chase{bar->key};
    if (live && s_chase.ended && t > end) {
        const double fov = c.fov;
        c = s_chase.end, c.fov = fov;
        return true;
    }
    // (its offset is from the object's origin, as saved, so a saved CHASE flies where it did; it looks at the look
    //  point: a B-wing whose wings fold stays in view, model_nodes.h)
    double p[3], r[9], lp[3];
    if (!chaseFrame(s, bar->at, at, p, r, lp)) return false;
    double want[3];
    for (int i = 0; i < 3; i++) want[i] = p[i] + r[i] * bar->off[0] + r[3 + i] * bar->off[1] + r[6 + i] * bar->off[2];
    if (live) {
        // (2026-12-18: the eased place was a world one, so at speed the camera fell behind what it flies with (about
        //  speed x smooth / 1.5: the B-wings flew past it in play, the scrub had them in frame). It eases its offset
        //  from it instead: its turns and bumps are smoothed, its speed is kept, as the scrub shows)
        double rel[3];
        for (int i = 0; i < 3; i++) rel[i] = want[i] - p[i];
        const double dt = t - s_chase.t;
        if (s_chase.t >= 0 && dt >= 0 && dt <= 0.25 && bar->smooth > 0.01) {
            const double k = 1.0 - std::exp(-dt * 1.5 / bar->smooth);
            for (int i = 0; i < 3; i++) s_chase.pos[i] += (rel[i] - s_chase.pos[i]) * k;
        } else {
            std::copy(rel, rel + 3, s_chase.pos);
        }
        s_chase.t = t;
        for (int i = 0; i < 3; i++) want[i] = p[i] + s_chase.pos[i];
    }
    c.x = want[0], c.y = want[1], c.z = want[2];
    if (bar->look == 2) face(c, r + 6);
    else if (bar->look == 1 && target) aim(c, tgt);
    else aim(c, lp);
    if (live && t >= end) s_chase.ended = true, s_chase.end = c;
    return true;
}
// one shot from every AI gun of obj through its own fire function (fire(owner r3, gun r4), gun +0x90, as AiGunFire?
// calls it), the gun's target (+8, a handle) set for the call: target's, or none (straight along the barrel)
void fireOnce(Ctx& c, u32 obj, u32 target) {
    for (const guns::Gun& g : guns::list(obj)) {
        if (g.ammo == 0) continue;
        const GuestFn fn = lookupFn(pk32(g.addr + 0x90));
        if (!fn) continue;
        const u32 was = pk32(g.addr + 8);
        wr32(g.addr + 8, target ? pk32(target + 0x14) : 0xFFFFFFFFu);
        ::rt::control::guestCall(c, fn, obj, g.addr);
        wr32(g.addr + 8, was);
    }
}
// FIRE's weapon (2026-12-18: "fire event -> ion cannon, fire event -> secondary (proton torpedos)"): how 0 LASERS
// (its AI guns, fireOnce), 1 ION (one ion bolt, LaserBoltFire look 2, from its middle: hardpoints::shootFrom), 2 TORPEDO
// (one proton torpedo through the game's launcher, hardpoints::launchFrom, X-wing torpedo sound 0x5). Both go at the AIM
// object's middle, else along its nose; any object, guns or not. The launcher fires along the object's own nose, so
// its turn (+0x84 rows) faces the target for the call and is put back right after (nothing is drawn in between)
void fireWeapon(Ctx& c, u32 obj, u32 target, int how) {
    if (how == 0) return fireOnce(c, obj, target);
    if (!guestPtr(obj) || (pk32(obj) & 2u)) return;
    double p[3], d[3], len = 0;
    for (u32 k = 0; k < 3; k++) p[k] = pkf(obj + 0xA8 + 4 * k);
    if (target && guestPtr(target) && !(pk32(target) & 2u)) {
        for (u32 k = 0; k < 3; k++) d[k] = pkf(target + 0xA8 + 4 * k) - p[k], len += d[k] * d[k];
        len = std::sqrt(len);
    }
    const bool aimed = std::isfinite(len) && len > 1.0;
    if (!aimed) {
        len = 0;
        for (u32 k = 0; k < 3; k++) d[k] = pkf(obj + 0x9C + 4 * k), len += d[k] * d[k];
        len = std::sqrt(len);
        if (!std::isfinite(len) || len < 1e-6) return;
    }
    for (double& v : d) v /= len;
    if (how == 1) {
        hardpoints::shootFrom(c, obj, p, d, 2, 0, 0.0, 0.0, 0.0);
        return;
    }
    u32 rows[9];
    for (u32 k = 0; k < 9; k++) rows[k] = pk32(obj + 0x84 + 4 * k);
    if (aimed) {  // (rows right, up, forward as shootFrom makes them, each its old length)
        double up[3] = {0, 1, 0};
        if (std::abs(d[1]) > 0.99) up[0] = 1, up[1] = 0;
        double r[3] = {up[1] * d[2] - up[2] * d[1], up[2] * d[0] - up[0] * d[2], up[0] * d[1] - up[1] * d[0]};
        const double rl = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
        for (double& v : r) v /= rl;
        const double u[3] = {d[1] * r[2] - d[2] * r[1], d[2] * r[0] - d[0] * r[2], d[0] * r[1] - d[1] * r[0]};
        const double* axes[3] = {r, u, d};
        for (u32 row = 0; row < 3; row++) {
            double l = 0;
            for (u32 k = 0; k < 3; k++) l += pkf(obj + 0x84 + 12 * row + 4 * k) * pkf(obj + 0x84 + 12 * row + 4 * k);
            l = std::sqrt(l) > 1e-6 ? std::sqrt(l) : 1.0;
            for (u32 k = 0; k < 3; k++) wrf(obj + 0x84 + 12 * row + 4 * k, axes[row][k] * l);
        }
    }
    hardpoints::launchFrom(c, objects::Fires::Proton, obj, 0, 15.0, 0x5);
    for (u32 k = 0; k < 9; k++) wr32(obj + 0x84 + 4 * k, rows[k]);
}
std::vector<u32> s_hiddenHere;  // objects HIDE events hid (shown again after a cutscene played in edit mode)
std::vector<u32> s_parked;      // placed ids a FREEZE+HIDE froze and hid (a MOVE / FIRE starting shows and wakes them)
// placed ids a FREEZE (or FREEZE+HIDE) froze, until a WAKE, BOOM or REMOVE or the cutscene's end: kept asleep every
// frame (keepFrozen), so what stands in for them later is frozen too (2026-12-15: "the tie frozen on the ground still
// flies and moves": a lone TIE is swapped for a flight group of one a frame after PLAY starts, so a FREEZE at 0 found
// nothing, and the stand-in, made awake, flew round its leader)
std::vector<u32> s_frozenIds;
void keepFrozen() {
    for (const u32 id : s_frozenIds) {
        u32 group = 0;
        const std::vector<u32> objs = worldspawn::objectsOfId(id, &group);
        if (group && !worldspawn::asleep(group)) worldspawn::setAsleep(group, true);  // (a flock: its fighters with it)
        for (const u32 obj : objs)
            if (!dead(obj) && !worldspawn::asleep(obj)) worldspawn::setAsleep(obj, true);
    }
}
// cutscene.release: placed id `id` is the script's again until the cutscene ends (not frozen, held, paced or a puppet)
void releaseId(u32 id) {
    {
        std::lock_guard lk(s_usedMu);
        std::erase(s_usedIds, id);
        if (std::find(s_releasedIds.begin(), s_releasedIds.end(), id) == s_releasedIds.end()) s_releasedIds.push_back(id);
    }
    std::erase(s_frozenIds, id);
    if (std::find(s_moveHeld.begin(), s_moveHeld.end(), id) != s_moveHeld.end()) std::erase(s_moveHeld, id), groupctl::release(id, false);
    for (const u32 obj : worldspawn::objectsOfId(id)) {
        if (worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);
        for (size_t i = 0; i < s_paced.size(); i++)
            if (s_paced[i].first == obj) {
                if (guestPtr(obj) && pk32(obj + 0x80) == s_paced[i].second) wr32(obj, pk32(obj) & ~kSceneFlag);
                s_paced.erase(s_paced.begin() + long(i));
                break;
            }
    }
    logf("cutscene", "object %u: released to its script (its events skipped until the cutscene ends)", id);
}
// a mark's work: BOOM, WAKE, FREEZE, SHOW, HIDE (a flight group: all its fighters)
void applyMark(const sg::Event& e) {
    if (sg::groupRow(e.id)) {  // (a GROUP row's: every member)
        for (const u32 id : idsOf(e.id)) {
            sg::Event m = e;
            m.id = id;
            applyMark(m);
        }
        return;
    }
    if (e.kind == sg::Kind::Wake || e.kind == sg::Kind::Boom) groupctl::release(e.id, true);  // (its own from now)
    else if (e.kind == sg::Kind::Freeze) groupctl::release(e.id, false);
    if (e.kind == sg::Kind::Freeze || e.kind == sg::Kind::FreezeHide) {  // (before the objects are looked up: kept from now)
        if (std::find(s_frozenIds.begin(), s_frozenIds.end(), e.id) == s_frozenIds.end()) s_frozenIds.push_back(e.id);
    } else if (e.kind == sg::Kind::Wake || e.kind == sg::Kind::Boom || e.kind == sg::Kind::Remove) {
        std::erase(s_frozenIds, e.id);
    }
    u32 group = 0;
    const std::vector<u32> objs = worldspawn::objectsOfId(e.id, &group);
    if (objs.empty()) return;
    switch (e.kind) {
    case sg::Kind::Boom:  // (a flight group: destroy takes every fighter in it, the group woken first)
        // its puppets let go (a MOVE or a recorded track held them: the TIE leader, held by its track, hung in
        // the air until the playback ended and then blew up, 2026-12-07)
        for (const u32 obj : objs)
            if (worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);
        worldspawn::destroy(group, e.how);
        break;
    case sg::Kind::Wake:  // (its AI on: awake, and no longer held where the editor placed it)
        worldspawn::setAsleep(group, false);
        worldspawn::letGo(group);
        break;
    case sg::Kind::Freeze: worldspawn::setAsleep(group, true); break;
    case sg::Kind::FreezeHide:
        worldspawn::setAsleep(group, true);
        for (const u32 obj : objs) worldspawn::setHidden(obj, true), s_hiddenHere.push_back(obj);
        if (std::find(s_parked.begin(), s_parked.end(), e.id) == s_parked.end()) s_parked.push_back(e.id);
        break;
    case sg::Kind::Remove:  // (a real mission: gone for good; the editor: hidden until the cutscene ends, the level keeps it)
        if (playmode::playing()) {
            for (const u32 obj : objs)
                if (worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);
            worldspawn::despawnId(e.id);
        } else {
            for (const u32 obj : objs) worldspawn::setHidden(obj, true), s_hiddenHere.push_back(obj);
        }
        break;
    case sg::Kind::Show:
    case sg::Kind::Hide:
        for (const u32 obj : objs) {
            worldspawn::setHidden(obj, e.kind == sg::Kind::Hide);
            if (e.kind == sg::Kind::Hide) s_hiddenHere.push_back(obj);
        }
        break;
    default: return;
    }
    logf("cutscene", "event %s: object %u (%zu object(s)) at %.1f s", sg::kindName(e.kind), e.id, objs.size(), e.t);
}
// ---- HYPERSPACE IN (2026-12-10, the Ison Corridor remake: "how do I spawn in the objects if they come in on
// hyperspace during a cutscene") -------------------------------------------------------------------------------------
// As Ison Corridor's intro (l02/01c00, decoded 2026-12-10) brings in its transports and frigate: nothing is hidden
// there; each ship waits ~108,000 units away, crosses ~100,000 in 2 frames (1/12 s), then eases from ~600 to ~60 a
// second over 1/3 s. Ours: the object arrives at the spot where it stands when its scene starts (where it was placed),
// along its nose. Before the bar: hidden (live) and parked 100,000 behind; the bar's first 1/12 s the jump, the rest
// an ease from 600 a second to a stop; at the bar's end it is let go on its spot (its own AI, a MOVE, the level's).
constexpr double kHyperFar = 100000.0, kHyperJump = 1.0 / 12.0, kHyperSpeed = 600.0;
std::vector<std::pair<u32, Pose>> s_hyperHome;  // object, its spot (its pose when its scene started)
std::vector<u32> s_hyperHeld;                   // objects a HYPERSPACE IN holds now
const Pose& hyperHome(u32 obj) {
    for (const auto& h : s_hyperHome)
        if (h.first == obj) return h.second;
    s_hyperHome.push_back({obj, poseNow(obj)});
    return s_hyperHome.back().second;
}
// how far behind its spot it is u seconds into a bar of dur (u < 0: not yet), and its speed then
double hyperBack(double u, double dur, double& speed) {
    const double jump = std::min(kHyperJump, dur * 0.5), ease = std::max(dur - jump, 1e-3);
    const double rest = kHyperSpeed * ease * 0.5;  // (from 600 a second to a stop over the ease)
    speed = 0;
    if (u < 0) return kHyperFar;
    if (u >= dur) return 0.0;
    if (u < jump) return speed = (kHyperFar - rest) / jump, kHyperFar + (rest - kHyperFar) * (u / jump);
    const double k = 1.0 - (u - jump) / ease;
    speed = kHyperSpeed * k;
    return rest * k * k;
}
// a flight group's member whose group a MOVE has by t (2026-12-10: "need ALL to move once done flying in"): its
// spot moves with the group's controller. A HYPERSPACE IN then ends on its moving spot, not on its placed one (it
// landed, then jumped forward to the group). Its place is the group's own spot (its saved offset in the
// controller's frame: where the controller holds it once let go); only a member the group has no spot for yet is
// carried from the scene's start (where the controller stood: the scene's GroupStart). (2026-12-10: a GroupStart
// saved before the group was re-formed sat 12 off the group's own frame, so each arrival dropped 12 when let go)
void carryWithGroup(const Scene& s, u32 id, double t, Pose& p) {
    const std::string name = groupctl::groupOf(id);
    if (name.empty() || !activeMove(s, groupId(name), t)) return;
    const auto g = std::find_if(s.groups.begin(), s.groups.end(), [&](const GroupStart& gs) { return gs.name == name; });
    double pos[3], rot[9];
    if (g == s.groups.end() || !groupctl::pose(name, pos, rot)) return;
    const auto carry = [&](const double v[3], bool point, double out[3]) {  // (start frame -> the frame now)
        double d[3], l[3];
        for (int i = 0; i < 3; i++) d[i] = v[i] - (point ? g->pos[i] : 0.0);
        for (int r = 0; r < 3; r++) l[r] = g->rot[3 * r] * d[0] + g->rot[3 * r + 1] * d[1] + g->rot[3 * r + 2] * d[2];
        for (int i = 0; i < 3; i++) out[i] = (point ? pos[i] : 0.0) + rot[i] * l[0] + rot[3 + i] * l[1] + rot[6 + i] * l[2];
    };
    // (the GroupStart may sit off the group's own frame, 2026-12-10: saved before the group was re-formed, 12
    //  off, so each arrival dropped 12 when let go): the whole member (a flight group's fighters too) is shifted so
    //  its placed object lands on the spot the group holds it at
    double shift[3] = {0, 0, 0};
    std::vector<groupctl::Spot> spots;
    groupctl::members(name, spots);
    const auto sp = std::find_if(spots.begin(), spots.end(), [&](const groupctl::Spot& o) { return o.id == id; });
    if (const u32 lead = worldspawn::objectOfId(id); lead && sp != spots.end()) {
        const Pose& lh = hyperHome(lead);
        const double at[3] = {lh.pos[0], lh.pos[1], lh.pos[2]};
        double carried[3];
        carry(at, true, carried);
        for (int i = 0; i < 3; i++)
            shift[i] = pos[i] + rot[i] * sp->off[0] + rot[3 + i] * sp->off[1] + rot[6 + i] * sp->off[2] - carried[i];
    }
    double at[3] = {p.pos[0], p.pos[1], p.pos[2]}, out[3];
    carry(at, true, out);
    for (int i = 0; i < 3; i++) p.pos[i] = float(out[i] + shift[i]);
    float m[9];
    rotOf(p.q, m);
    for (int row = 0; row < 3; row++) {
        const double w[3] = {m[3 * row], m[3 * row + 1], m[3 * row + 2]};
        carry(w, false, out);
        for (int i = 0; i < 3; i++) m[3 * row + i] = float(out[i]);
    }
    quatOf(m, p.q);
}
// The HYPERSPACE IN objects at t on the scene's clock (live: playing, they hide before and get their speed; not: a
// scrub or a skip's end). A MOVE starting after its HYPERSPACE IN has the object from then.
void placeHypers(Ctx& c, const Scene& s, double t, bool live) {
    for (const sg::Event& e : s.events) {
        if (e.kind != sg::Kind::Hyper) continue;
        if (std::any_of(s.events.begin(), s.events.end(),  // (a later one of the same row has it once it starts)
                        [&](const sg::Event& o) { return o.kind == sg::Kind::Hyper && o.id == e.id && o.t > e.t && o.t <= t; }))
            continue;
        const double u = t - e.t;
        for (const u32 id : idsOf(e.id)) {
            if (boomed(s, id, t)) continue;
            const sg::Event* mv = activeMove(s, id, t);
            const bool moved = mv && mv->t > e.t;
            // (a MOVE of its own starting after the bar's start: it comes in at that MOVE's start, on its path,
            //  2026-12-18: Vader came out of hyperspace at his scene's start spot, then jumped onto his path)
            const sg::Event* next = nullptr;
            for (const sg::Event& o : s.events)
                if (o.kind == sg::Kind::Move && o.id == id && o.t > e.t && (!next || o.t < next->t)) next = &o;
            const std::vector<u32> objs = worldspawn::objectsOfId(id);
            for (size_t k = 0; k < objs.size(); k++) {
                const u32 obj = objs[k];
                if (control::find(obj) || dead(obj) || obj == s_editHeld) continue;
                Pose home = hyperHome(obj);
                if (Pose onPath; next && movePose(c, *next, obj, int(k), next->t, onPath)) home = onPath;
                else carryWithGroup(s, id, t, home);  // (its spot in a moving group)
                const auto held = std::find(s_hyperHeld.begin(), s_hyperHeld.end(), obj);
                if (u >= e.dur) {  // (arrived: let go on its spot, once)
                    if (held == s_hyperHeld.end()) continue;
                    s_hyperHeld.erase(held);
                    if (!moved) putAt(obj, home);
                    for (const u32 o : {0xB4u, 0xB8u, 0xBCu}) wrf(obj + o, 0.0);
                    if (!moved) wrf(obj + 0xC0, 0.0);
                    if (!moved && worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);
                    continue;
                }
                double v = 0;
                const double back = hyperBack(u, e.dur, v);
                if (moved) {  // (its MOVE has it now: still slowing from the jump, behind its spot on the path)
                    if (held == s_hyperHeld.end()) s_hyperHeld.push_back(obj);
                    if (worldspawn::hidden(obj)) worldspawn::setHidden(obj, false);
                    Pose p = poseNow(obj);
                    float pm[9];
                    rotOf(p.q, pm);
                    for (int i = 0; i < 3; i++) p.pos[i] = float(p.pos[i] - pm[6 + i] * back);
                    putAt(obj, p);
                    continue;
                }
                float m[9];
                rotOf(home.q, m);
                Pose p = home;
                for (int i = 0; i < 3; i++) p.pos[i] = float(home.pos[i] - m[6 + i] * back);
                spinPose(s, id, t, p);
                if (u < 0 && live && !worldspawn::hidden(obj)) worldspawn::setHidden(obj, true), s_hiddenHere.push_back(obj);
                if (!worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, true);
                if (held == s_hyperHeld.end()) s_hyperHeld.push_back(obj);
                putAt(obj, p);
                // (its velocity: engines and trails; none in the jump, as the original zeroes it on a jump of 2500+)
                const double sv = live && u >= kHyperJump ? v : 0.0;
                for (int i = 0; i < 3; i++) wrf(obj + 0xB4 + 4 * u32(i), m[6 + i] * sv);
                wrf(obj + 0xC0, sv);
            }
        }
    }
}
// SPIN on an object that stands (no MOVE on it then, no HYPERSPACE IN holding it): held where it stood when its scene
// started (or where it was when the scrub began), turned
std::vector<std::pair<u32, Pose>> s_spinHome;
void placeSpins(const Scene& s, double t) {
    std::vector<u32> done;
    for (const sg::Event& e : s.events) {
        if (e.kind != sg::Kind::Spin) continue;
        for (const u32 id : idsOf(e.id)) {
            if (std::find(done.begin(), done.end(), id) != done.end()) continue;
            done.push_back(id);
            if (activeMove(s, id, t) || boomed(s, id, t) || ownMove(s, id, -1.0, t) || editHeld(id)) continue;
            if (const Actor* ka = actorOf(s, id); ka && keyedAt(*ka, t)) continue;  // (its KEYFRAMES have it)
            // (2026-12-18: a member its GROUP row's MOVE carries was held at its start spot, left behind by the group:
            //  it turns on its spot in the group as the group stands now, the controller's pose (play) or the MOVE's
            //  (the scrub), as moveGroup puts it there)
            bool carried = false;
            Pose spot;
            if (const std::string gname = groupctl::groupOf(id); !gname.empty())
                if (const sg::Event* gmv = activeMove(s, groupId(gname), t)) {
                    std::vector<groupctl::Spot> spots;
                    groupctl::members(gname, spots);
                    double gp[3], gr[9];
                    const bool posed = s_run.phase != Phase::Off ? groupctl::pose(gname, gp, gr) : groupPose(*gmv, t, gp, gr);
                    for (const groupctl::Spot& sp : spots)
                        if (sp.id == id && posed) {
                            float m[9];
                            for (int i = 0; i < 3; i++) {
                                spot.pos[i] = float(gp[i] + gr[i] * sp.off[0] + gr[3 + i] * sp.off[1] + gr[6 + i] * sp.off[2]);
                                for (int row = 0; row < 3; row++)
                                    m[3 * row + i] = float(gr[i] * sp.rot[3 * row] + gr[3 + i] * sp.rot[3 * row + 1] + gr[6 + i] * sp.rot[3 * row + 2]);
                            }
                            quatOf(m, spot.q);
                            carried = true;
                        }
                }
            for (const u32 obj : worldspawn::objectsOfId(id)) {
                if (control::find(obj) || dead(obj) ||
                    std::find(s_hyperHeld.begin(), s_hyperHeld.end(), obj) != s_hyperHeld.end())
                    continue;
                auto it = std::find_if(s_spinHome.begin(), s_spinHome.end(), [&](const auto& h) { return h.first == obj; });
                if (it == s_spinHome.end()) s_spinHome.push_back({obj, poseNow(obj)}), it = s_spinHome.end() - 1;
                if (!spinned(s, id, t)) continue;  // (not yet: as it is)
                Pose p = carried ? spot : it->second;
                spinPose(s, id, t, p);
                applyKeys(s, id, t, p);  // (ON PATH keys)
                if (!worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, true);
                putAt(obj, p);
                posed(obj, p);
            }
        }
    }
}
// MOVEs still going when their scene ends go on in the next scenes (2026-12-10: "a single move path can last
// several scene cuts instead of me remaking the entire move each scene"): copies on the next scene's clock (their start
// that much earlier, before its 0). A MOVE of the next scene's own for the same row takes over from its start; a
// START reset scene drops them.
std::vector<sg::Event> s_carry;
Scene withCarry(const Scene& s) {
    Scene out = s;
    out.events.insert(out.events.end(), s_carry.begin(), s_carry.end());
    return out;
}
// at the end of scene s (its carried MOVEs in it): the ones that go on past its end, for the next
void carryOn(const Scene& s) {
    std::vector<sg::Event> next;
    std::vector<u32> seen;
    for (const sg::Event& e : s.events) {
        if (e.kind != sg::Kind::Move || std::find(seen.begin(), seen.end(), e.id) != seen.end()) continue;
        seen.push_back(e.id);
        const sg::Event* mv = activeMove(s, e.id, s.length);
        if (!mv || mv->t + mv->dur <= s.length + 1e-6 || next.size() >= 256) continue;
        sg::Event moved = *mv;
        moved.t -= s.length;
        next.push_back(moved);
    }
    s_carry = std::move(next);
}
void hyperReset() {
    s_hyperHome.clear();
    s_hyperHeld.clear();
    s_spinHome.clear();
    s_carry.clear();
    s_groupEase.clear();
}
// ---- special units (2026-12-07): LAND / TAKE OFF / WINGS / DROP CARGO through shuttle.cpp's Lua (ai.land,
// ai.takeoff, ai.land_wings, ai.drop_cargo, ai.flyby_drop), called as the built-in "scripts" mod's own (the drops run
// on its timers; it is always loaded, so they play in any build, editor or not). They run in real time from their start; a LAND fits its bar (ai.land within: the wings fold inside it); a
// skip lands / takes off at once (a drop only lands: no cargo); the scrub shows them (scrubActions). Cargo is
// world.spawn's: the editor's reset removes it with the rest.
constexpr gaddr::GameAddr kWingsOpen{0x7FCE0804u}, kWingsClose{0x7FCE08D4u};  // AiGenericMovingFiringObjectWithWings vt +0x6C / +0x70
// what a row's object can do besides the common events (scene_graph.h kFlies ...)
u32 unitCaps(u32 obj) {
    if (!obj) return 0;
    const u32 cls = u32(track::objectClass(obj));
    const u32 parts = cls == 0x28 ? sg::kParts : 0u;  // (a Star Destroyer: core.destroy's parts, 2026-12-18)
    if (objects::classGroup(cls) != "starship") return parts;
    u32 caps = sg::kFlies | parts;
    const u32 vt = pk32(obj + 0x80);
    if (vt && pk32(vt + 0x6C) == kWingsOpen && pk32(vt + 0x70) == kWingsClose) caps |= sg::kWings;
    if (cls == 0xA1 || cls == 0xA2) caps |= sg::kLander;
    if (hidetail::seated(pk32(obj + 0xC8))) caps |= sg::kSeat;  // (PILOT IN COCKPIT)
    return caps;
}
// what a SPAWN's unit can do, by its class (it isn't there in edit mode)
u32 capsOfClass(u32 cls) {
    const u32 parts = cls == 0x28 ? sg::kParts : 0u;
    if (objects::classGroup(cls) != "starship") return parts;
    u32 caps = sg::kFlies | parts;
    if (cls == 0x75) caps |= sg::kWings;
    if (cls == 0xA1 || cls == 0xA2) caps |= sg::kLander;
    return caps;
}
// a unit's name in the editor's lists (cutscene.set_units), else its class
std::string unitName(u32 cls) {
    for (const sg::Unit& u : s_units)
        if (u.cls == cls) return u.label;
    char b[16];
    std::snprintf(b, sizeof b, "CLASS %02X", cls);
    return b;
}
constexpr const char* kScriptsMod = "scripts";  // (leveleditor\scripts: built in, always on)
int scriptsMod() {
    for (int i = 0; i < lua::modCount(); i++)
        if (std::string(lua::modName(i)) == kScriptsMod) return i;
    return -1;
}
// ai.<fn>(args...) on the scripts mod's behalf
template <class... A>
void aiCall(const char* fn, A&&... args) {
    const int mod = lua::started() ? scriptsMod() : -1;
    if (mod < 0) return logf("cutscene", "ai.%s: the %s mod is not running", fn, kScriptsMod);
    const sol::object ai = lua::state()["ai"];
    const sol::object f = ai.is<sol::table>() ? ai.as<sol::table>()[fn] : sol::object();
    if (!f.is<sol::protected_function>()) return logf("cutscene", "ai.%s: not there (rebuild?)", fn);
    const sol::object r = lua::call(lua::Callback{f.as<sol::protected_function>(), mod}, std::forward<A>(args)...);
    if (r.is<bool>() && !r.as<bool>()) logf("cutscene", "ai.%s refused", fn);
}
// where fighter k of e's object sets down: the path's end facing along it, else right below where it is; a group's
// fighters side by side (kFormation x 1.5 apart)
void spotOf(const sg::Event& e, u32 obj, int k, double& x, double& z, double& yaw) {
    double pos[3] = {pkf(obj + 0xA8), 0, pkf(obj + 0xB0)}, dir[3] = {pkf(obj + 0x9C), 0, pkf(obj + 0xA4)};
    if (!e.path.empty()) {
        bool closed = false;
        const double len = splinepath::pathLength(e.path, &closed);
        double p[3], d[3];
        if (len >= 0 && splinepath::pointAt(e.path, len, p, d)) std::copy(p, p + 3, pos), std::copy(d, d + 3, dir);
    }
    yaw = yawOf(dir);
    const double side = k == 0 ? 0.0 : (k % 2 ? 1.0 : -1.0) * ((k + 1) / 2) * kFormation * 1.5, a = yaw * kPi / 180.0;
    x = pos[0] + std::cos(a) * side, z = pos[2] - std::sin(a) * side;
}
// where a LAND / DROP of e sets down when nothing sets its height: what stands at its spot (as the shuttle finds it)
double foundHeight(Ctx& c, const sg::Event& e) {
    const u32 obj = firstObject(e.id);
    if (!obj) return std::numeric_limits<double>::quiet_NaN();
    double x, z, yaw, y = 0;
    spotOf(e, obj, 0, x, z, yaw);
    return worldspawn::surfaceHeight(c, x, z, y, obj) ? y : double(pkf(obj + 0xAC));
}
// e starts (quick: a skip's, at once)
void startAction(const sg::Event& e, bool quick) {
    if (sg::groupRow(e.id)) {  // (a GROUP row's: every member)
        for (const u32 id : idsOf(e.id)) {
            sg::Event m = e;
            m.id = id;
            startAction(m, quick);
        }
        return;
    }
    if (e.kind == sg::Kind::Drop) {  // (retired 2026-12-18: the lander's DROP action script drops; a MOVE on its drop path
        //  sets it off. A saved DROP CARGO / FLY-BY DROP bar loads and shows, and does nothing)
        logf("cutscene", "event drop: object %u: DROP CARGO / FLY-BY DROP events are retired (its DROP action script drops)", e.id);
        return;
    }
    if (e.kind != sg::Kind::Wings) groupctl::release(e.id, true);  // (LAND ...: its own from now)
    u32 group = 0;
    const std::vector<u32> objs = worldspawn::objectsOfId(e.id, &group);
    if (objs.empty()) return;
    if (group && worldspawn::asleep(group)) worldspawn::setAsleep(group, false);
    sol::state& L = lua::state();
    const double time = quick ? 0.1 : e.dur;
    for (size_t k = 0; k < objs.size(); k++) {
        const u32 obj = objs[k];
        const double h = double(pk32(obj + 0x14));
        // (WINGS: a puppet stays one, its wings move in its cutscene update, hle_game.cpp puppetWings; let go for a frame
        //  its AI flew it off its track: a jerk at the mark)
        if (worldspawn::isPuppet(obj) && e.kind != sg::Kind::Wings) worldspawn::requestPuppet(obj, false);
        if (e.kind == sg::Kind::Wings) {
            // (a WINGS mark at the scene's start, or a skip's, snaps them there: 2026-12-18, "closed S-foils, then
            //  open them" = WINGS UP at 0 and WINGS DOWN later)
            aiCall("land_wings", h, e.how == 1 ? "down" : "up", quick || e.t < 0.05);
        } else if (e.kind == sg::Kind::TakeOff) {
            aiCall("takeoff", h, L.create_table_with("time", time));
        } else {
            double x, z, yaw;
            spotOf(e, obj, int(k), x, z, yaw);
            const sol::table spot = L.create_table_with("x", x, "z", z, "yaw", yaw);
            const sol::object surface = std::isfinite(e.height) ? sol::make_object(L, e.height) : sol::object(sol::lua_nil);
            if (e.kind == sg::Kind::Land || quick) {
                sol::table o = L.create_table_with("time", e.kind == sg::Kind::Land ? time : 0.1, "within", time);
                o["surface"] = surface;
                aiCall("land", h, spot, o);
            } else if (e.how == 1) {
                aiCall("flyby_drop", h, spot);
            } else {
                aiCall("drop_cargo", h, spot, L.create_table_with("surface", surface));
            }
        }
    }
    logf("cutscene", "event %s%s: object %u (%zu object(s)) at %.1f s", sg::kindName(e.kind), quick ? " (skip: at once)" : "", e.id,
         objs.size(), e.t);
}
// A MOVE or FIRE starting shows its object (a flight group: all its fighters) if a HIDE hid it (2026-12-07: "I
// have to unhide it?": HIDE at 0, MOVE later is how he hides something until it comes in); a FREEZE+HIDE's wakes too
// ---- SPAWN (2026-12-07: "cant have a second mid-game cutscene since theres no way to spawn anything after the
// initial play"): the unit is made when its mark comes (world_spawn.cpp spawnForScene), with the event's placed id, so
// the later events of its row work on it. REMOVE: it goes when the cutscene ends; STAY: it stays, run by the game (the
// default AI takes it in a play test). The editor's reset removes them all (they aren't in its layout).
struct MadeSpawn {
    u32 id;
    bool remove;
};
std::vector<MadeSpawn> s_madeSpawns;  // made while this cutscene plays
void spawnUnit(const sg::Event& e) {
    if (worldspawn::objectOfId(e.id) || worldspawn::idPending(e.id)) return;  // (there already)
    worldspawn::SceneSpawn ss;
    ss.uid = e.id, ss.cls = e.unit, ss.count = e.count;
    std::copy(e.pos, e.pos + 3, ss.pos);
    ss.yaw = e.yaw;
    if (!e.path.empty()) {
        double p[3], d[3];
        if (splinepath::pointAt(e.path, 0.0, p, d)) std::copy(p, p + 3, ss.pos), ss.yaw = yawOf(d);
        if (e.ride) ss.followPath = e.path, ss.followSpeed = e.speed;
    }
    if (const std::string why = worldspawn::spawnForScene(ss); !why.empty()) {
        logf("cutscene", "SPAWN class %02X (object %u): %s", e.unit, e.id, why.c_str());
        return;
    }
    s_madeSpawns.push_back({e.id, e.how == 0});
    logf("cutscene", "SPAWN class %02X as object %u at (%.0f, %.0f, %.0f)%s", e.unit, e.id, ss.pos[0], ss.pos[1], ss.pos[2],
         ss.followPath.empty() ? "" : " riding its path");
}
void showFor(const sg::Event& e) {
    if (sg::noObject(e.kind)) return;  // (the camera's, the text's: viewAt, publishTexts)
    if (sg::groupRow(e.id)) {  // (a GROUP row's: every member)
        for (const u32 id : idsOf(e.id)) {
            sg::Event m = e;
            m.id = id;
            showFor(m);
        }
        return;
    }
    bool any = false;
    u32 group = 0;
    for (const u32 obj : worldspawn::objectsOfId(e.id, &group))
        if (worldspawn::hidden(obj)) worldspawn::setHidden(obj, false), any = true;
    if (const auto it = std::find(s_parked.begin(), s_parked.end(), e.id); it != s_parked.end() && group) {
        s_parked.erase(it);
        worldspawn::setAsleep(group, false);
        worldspawn::letGo(group);
        any = true;
    }
    // a MOVE or HYPERSPACE IN starting on a FREEZE (or FREEZE+HIDE) object: no longer kept asleep (2026-12-18:
    // Vader FREEZE+HIDE at 0, HYPERSPACE IN + MOVE later "just floating in 1 spot", the preview fine: keepFrozen put
    // the lone TIE back to sleep every frame in play, and an asleep puppet's draw pose isn't rebuilt (its cutscene
    // update doesn't run), so it was drawn where it stood while the cutscene moved it. A scrub runs no keepFrozen)
    if ((e.kind == sg::Kind::Move || e.kind == sg::Kind::Hyper) &&
        std::find(s_frozenIds.begin(), s_frozenIds.end(), e.id) != s_frozenIds.end()) {
        std::erase(s_frozenIds, e.id);
        std::erase(s_parked, e.id);
        if (group) worldspawn::setAsleep(group, false);
        for (const u32 obj : worldspawn::objectsOfId(e.id))
            if (!dead(obj) && worldspawn::asleep(obj)) worldspawn::setAsleep(obj, false);
        logf("cutscene", "event %s: object %u no longer frozen at %.1f s (it moves now)", sg::kindName(e.kind), e.id, e.t);
    }
    if (any) logf("cutscene", "event %s: object %u shown (it was hidden) at %.1f s", sg::kindName(e.kind), e.id, e.t);
}
// the scene's events in time order (the same time: as added)
std::vector<const sg::Event*> byTime(const Scene& s) {
    std::vector<const sg::Event*> v;
    for (const sg::Event& e : s.events) v.push_back(&e);
    std::stable_sort(v.begin(), v.end(), [](const sg::Event* a, const sg::Event* b) { return a->t < b->t; });
    return v;
}
// ACTION (2026-12-15): the Lua event "cutscene_action" (object, action, target, options) for each of the row's objects
// (a GROUP row: each member); target 0 = none. Both are the objects' game handles (+0x14, what world.info and the
// rest of world.* take; an address isn't). leveleditor\scripts\cutscene_actions.lua runs it through core.actions.
// A world action (cutscene.set_actions' `world`: the weather) goes off once with object 0, whatever the row holds now
bool worldAction(const std::string& name) {
    for (const sg::ActionDef& a : s_actions)
        if (a.name == name) return a.world;
    return false;
}
// skip (2026-12-18: "skipping cutscenes skips all events", a Star Destroyer's blow_up left it whole): a skip gives
// the object ones as "cutscene_action_skip", same args: the action's end state at once (core.actions settle)
void runAction(const sg::Event& e, bool skip = false) {
    if (e.text.empty()) return;
    if (worldAction(e.text)) {
        emit("cutscene_action", 0.0, e.text, 0.0, e.opts);
        logf("cutscene", "%.1f s: ACTION %s (the whole level)", e.t, e.text.c_str());
        return;
    }
    const u32 targetObj = e.at ? firstObject(e.at) : 0;
    const u32 target = targetObj ? pk32(targetObj + 0x14) : 0;
    int n = 0;
    for (const u32 id : idsOf(e.id))
        for (const u32 obj : worldspawn::objectsOfId(id)) {
            emit(skip ? "cutscene_action_skip" : "cutscene_action", double(pk32(obj + 0x14)), e.text, double(target), e.opts);
            n++;
        }
    logf("cutscene", "%.1f s: ACTION %s%s on %d object(s)%s", e.t, e.text.c_str(), skip ? " (skip: its end at once)" : "", n,
         e.at && !target ? " (its AT object is gone)" : "");
}
// The events from `from` (not included; < 0: the scene starts) to `to` (seconds on the scene's clock): the marks
// passed go off, FIRE bars fire the shots that fall in between, the MOVE objects go where they are at `to`.
void playEvents(Ctx& c, const Scene& s, double from, double to) {
    for (const sg::Event* ep : byTime(s)) {
        const sg::Event& e = *ep;
        if (e.bar() && from < e.t && e.t <= to) showFor(e);
        if ((e.kind == sg::Kind::Voice || e.kind == sg::Kind::Sound) && from < e.t && e.t <= to) hear(e);
        if (e.kind == sg::Kind::Call && from < e.t && e.t <= to && !e.text.empty()) {  // (HIDDEN FOR CUTSCENE objects come in)
            logf("cutscene", "%.1f s: CALL %s", e.t, e.text.c_str());
            worldspawn::callWaiting(e.text);
        }
        if (sg::noObject(e.kind)) continue;
        if (e.kind == sg::Kind::Spawn) {
            if (from < e.t && e.t <= to) spawnUnit(e);
            continue;
        }
        // (2026-12-18) a MOVE starts: "cutscene_move" (object, path, speed) for each of its objects first, so a
        // script can take it (cutscene.release) before the MOVE has it: a lander's DROP sets off along its drop path
        if (e.kind == sg::Kind::Move && from < e.t && e.t <= to && !sg::groupRow(e.id) && !released(e.id))
            for (const u32 obj : worldspawn::objectsOfId(e.id)) emit("cutscene_move", double(pk32(obj + 0x14)), e.path, e.speed);
        // (a BOOM / REMOVE still goes off on one its script has: 2026-12-18, a CRASH on an AT-ST lander flying its DROP
        //  did nothing. The end of its story: the script sees it gone)
        if (released(e.id) && e.kind != sg::Kind::Boom && e.kind != sg::Kind::Remove) continue;
        if (e.action() || e.kind == sg::Kind::Wings) {
            if (from < e.t && e.t <= to) startAction(e, false);
            continue;
        }
        if (e.kind == sg::Kind::Action) {
            if (from < e.t && e.t <= to) runAction(e);
            continue;
        }
        if (e.kind == sg::Kind::Move || e.kind == sg::Kind::TargetMove || e.kind == sg::Kind::Hyper || e.kind == sg::Kind::Spin) continue;
        if (e.kind != sg::Kind::Fire) {
            if (from < e.t && e.t <= to) applyMark(e);
            continue;
        }
        double begin = e.t, end = e.t + e.dur;
        const double step = 1.0 / std::max(e.rate, 0.5);
        if (e.take)  // (a REC FLIGHT take's shots: only inside its ship's trimmed track)
            for (const Actor& a : s.actors)
                if (a.id == e.id && a.track.size() > 1) begin = std::max(begin, trackFrom(a)), end = std::min(end, trackTo(a));
        if (to < begin || from >= end) continue;
        std::vector<u32> owners;
        for (const u32 id : idsOf(e.id))
            for (const u32 obj : worldspawn::objectsOfId(id)) owners.push_back(obj);
        const u32 target = e.at ? firstObject(e.at) : 0;
        worldspawn::firingOnPurpose(true);  // (a held object's bolts let through, hle AiLaserBoltFire)
        int shots = 0;
        for (double n = from < e.t ? 0.0 : std::floor((from - e.t) / step) + 1.0; shots < 4; n += 1.0) {
            const double at = e.t + n * step;
            if (at > to || at >= end) break;
            if (at < begin) continue;  // (trimmed off)
            for (const u32 obj : owners) fireWeapon(c, obj, target, e.how);
            shots++;
        }
        worldspawn::firingOnPurpose(false);
    }
    placeMoves(c, s, to, true, true);
    placeHypers(c, s, to, true);
    placeSpins(s, to);
}
// A skip: a scene's events after `from`, as the scene would have left them (the marks go off, the MOVE objects stand
// where their paths take them; no shots)
void settleEvents(Ctx& c, const Scene& s, double from) {
    for (const sg::Event* e : byTime(s)) {
        if (e->t > from && e->kind == sg::Kind::Call && !e->text.empty()) worldspawn::callWaiting(e->text);  // (a skip: they still come)
        if (e->t > from && e->kind == sg::Kind::Action) runAction(*e, !worldAction(e->text));  // (a world one runs: it stays)
        if (e->t <= from || sg::noObject(e->kind) || e->kind == sg::Kind::Action) continue;
        if (released(e->id) && e->kind != sg::Kind::Boom && e->kind != sg::Kind::Remove) continue;  // (cutscene.release: its script has it; BOOM / REMOVE still)
        if (e->kind == sg::Kind::Spawn) {  // (a skip: one that stays is made; one that goes would go at once)
            if (e->how == 1) spawnUnit(*e);
            continue;
        }
        if (e->bar()) showFor(*e);
        if (e->action() || e->kind == sg::Kind::Wings) startAction(*e, true);
        else if (!e->bar()) applyMark(*e);
    }
    placeMoves(c, s, kMaxLength * 2.0, false, false);
    placeHypers(c, s, kMaxLength * 2.0, false);
    placeSpins(s, kMaxLength * 2.0);
}

void enterScene(Ctx& c, const Step& st, const Scene& s) {
    s_run.phase = Phase::Scene;
    s_run.scene = st.scene;
    s_run.t = 0;
    s_chase = Chase{};
    s_radius.clear();  // (ZOOM FIT sizes: objects may have been made again at the same address)
    s_groupEase.clear();  // (a group MOVE of this scene eases from where its group is now)
    showCamera(st.cut, s, 0.0);
    publishTexts(&s, 0.0);
    placeActors(s, 0.0, true);
    playEvents(c, s, -1.0, 0.0);
    s_bars = s.letterbox && !taking();  // (a REC FLIGHT take: no letterbox, no fades)
    s_freeze = s.freeze;
    s_black = s.fadeIn > 0 && !taking() ? 1.0 : 0.0;
    logf("cutscene", "cutscene %d scene %d: %.1f s (fade in %.1f, out %.1f, gap %.1f), music %s, world %s", st.cut, st.scene,
         s.length, s.fadeIn, s.fadeOut, s.gap, s.music.c_str(), s.freeze ? "frozen" : "running");
    emit("scene_start", st.cut, st.scene);
}

void startAt(Ctx& c, size_t at);
bool s_realReset = false;  // the START reset now is a real play's (worldspawn::realReset), not the editor's PLAY
// A skip over a START reset scene (2026-12-18, the editor and a real play alike): the placed objects are made again
// as that scene would, and once they are, the scenes from the last reset one on settle (skipSettle). Before then the
// skip settles only what isn't a placed object (world ACTIONs, CALLs).
std::vector<Step> s_skipAfter;  // the scenes to settle once the reset's objects are made (empty: none waiting)
bool s_skipReal = false;        // that reset is a real play's
void settleEnd() {  // (what the end of a cutscene lets go after its events settled)
    if (!playmode::playing())
        for (const u32 obj : s_hiddenHere) worldspawn::setHidden(obj, false);
    s_hiddenHere.clear();
    s_parked.clear();
    s_frozenIds.clear();
    hyperReset();
}

// ---- a stand-in (2026-12-23, cutscene.play's stand_in): a FAIL CUTSCENE made with one ship of a group, played by the one
// that is left. The cutscene's own data names another placed object while it plays, and is put back when it is over
struct StandIn {
    u32 id = 0;             // who plays the part (0 none)
    std::vector<u32> of;    // whose part: the first of these the cutscene shows
};
StandIn s_standReq;         // cutscene.play asked for it (begin takes it)
std::vector<Cut> s_standKept;  // the cutscenes as they were
void standBack() {
    for (Cut& kept : s_standKept)
        if (Cut* k = cutOf(kept.n)) *k = std::move(kept);
    s_standKept.clear();
}
void standIn(const std::vector<Step>& list) {
    standBack();
    const StandIn want = std::exchange(s_standReq, StandIn{});
    if (!want.id || list.empty()) return;
    Cut* k = cutOf(list.front().cut);
    if (!k) return;
    // each place of the cutscene that names a placed object
    const auto each = [&](Cut& cut, const auto& fn) {
        for (Scene& s : cut.scenes) {
            for (Actor& a : s.actors) fn(a.id);
            for (sg::Event& e : s.events) fn(e.id), fn(e.at);
            for (u32& p : s.pilots) fn(p);
            if (s.target.on) fn(s.target.follow);
        }
    };
    std::vector<u32> shows;
    each(*k, [&](u32& id) { shows.push_back(id); });
    const auto has = [&](u32 id) { return std::find(shows.begin(), shows.end(), id) != shows.end(); };
    if (has(want.id)) return;  // (it is in the cutscene itself)
    const auto part = std::find_if(want.of.begin(), want.of.end(), has);
    if (part == want.of.end()) return;
    s_standKept.push_back(*k);
    const u32 was = *part;
    each(*k, [&](u32& id) { if (id == was) id = want.id; });
    logf("cutscene", "cutscene %d: placed #%u plays #%u's part", k->n, want.id, was);
}

// (c: the game's registers for a skip whose scene graph events are settled (B / START / Esc, cutscene.stop); nullptr:
// a level or mission ending, its events left as they are)
void finish(bool skipped, const char* why, Ctx* c = nullptr) {
    if (s_run.phase == Phase::Off) return;
    if (s_run.phase == Phase::Scene && skipped) emit("scene_end", s_run.cut, s_run.scene);
    // (a skip over a START reset scene: the last one left resets now; one being reset (Resetting) already is)
    size_t resetAt = s_run.list.size();
    if (skipped && c) {
        for (size_t i = s_run.at; i < s_run.list.size(); i++)
            if (const Scene* sc = sceneOf(s_run.list[i]); sc && sc->reset && (i > s_run.at || s_run.phase == Phase::Resetting)) resetAt = i;
        if (resetAt < s_run.list.size()) {
            bool real = s_realReset;
            std::string why;
            if (s_run.phase != Phase::Resetting) {  // (one under way already makes the same objects)
                real = !worldspawn::scenePlaying();
                why = real ? worldspawn::realReset() : worldspawn::sceneEnd();
            }
            if (why.empty()) {
                s_skipAfter.assign(s_run.list.begin() + std::ptrdiff_t(resetAt), s_run.list.end());
                s_skipReal = real;
                s_dead.clear();
                logf("cutscene", "skip: cutscene %d scene %d resets: the placed objects are made again, then %zu scene(s) settle",
                     s_run.list[resetAt].cut, s_run.list[resetAt].scene, s_skipAfter.size());
            } else {
                logf("cutscene", "skip: START reset: %s: the scenes settle as they are", why.c_str());
                resetAt = s_run.list.size();
            }
        }
    }
    if (skipped)  // (a skip: the puppets of what was left go to where those scenes end, their events go off)
        for (size_t i = s_run.at; i < s_run.list.size() && i < resetAt; i++)
            if (const Scene* sc = sceneOf(s_run.list[i])) {
                if (i == s_run.at && s_run.phase == Phase::Gap) continue;  // (over already)
                if (resetAt < s_run.list.size()) {  // (its placed objects are made again: only what stays without them)
                    if (c)
                        for (const sg::Event* e : byTime(*sc))
                            if (e->t > (i == s_run.at && s_run.phase == Phase::Scene ? s_run.t : -1.0)) {
                                if (e->kind == sg::Kind::Call && !e->text.empty()) worldspawn::callWaiting(e->text);
                                if (e->kind == sg::Kind::Action && worldAction(e->text)) runAction(*e);
                            }
                    continue;
                }
                for (const Actor& a : sc->actors)
                    if (const u32 obj = worldspawn::objectOfId(a.id); obj && moves(a)) putAt(obj, endPose(a));
                if (c) settleEvents(*c, *sc, i == s_run.at && s_run.phase == Phase::Scene ? s_run.t : -1.0);
            }
    settleEnd();  // (edit mode: what its HIDE events hid shows again, as the editor puts things back)
    if (s_run.musicPaused) s_musicResume = true;  // (a scene's song plays on until something else sets one)
    const int cut = s_run.cut;
    camrig::release(kRig);
    s_backFrom = s_black.load();
    s_backStart = SDL_GetTicks();
    s_black = 0.0;
    s_bars = false;
    s_freeze = false;
    s_holdPlayer = false;
    s_playing = false;
    {
        std::lock_guard lk(s_usedMu);
        s_usedIds.clear();
        s_releasedIds.clear();
    }
    s_run = Run{};
    s_timers.clear();
    s_dead.clear();
    s_frozenIds.clear();
    worldspawn::releasePuppets();
    releasePaced();
    if (!playmode::playing())  // (edit mode: the controllers it drove back where they stood)
        for (const Driven& d : s_driven) groupctl::place(d.name, d.pos, d.rot);
    s_driven.clear();
    s_moveHeld.clear();
    groupctl::releaseAll();
    for (const MadeSpawn& m : s_madeSpawns)
        if (m.remove) worldspawn::despawnId(m.id);
    s_madeSpawns.clear();
    publishTexts(nullptr, 0.0);
    logf("cutscene", "cutscene %d %s (%s)", cut, skipped ? "skipped" : "over", why);
    standBack();
    ext::cutsceneEnd(skipped);
    emit("cutscene_end", cut, skipped);
}

// a skip's scenes from its last START reset on, once the placed objects are made again (finish): their events settle
void skipSettle(Ctx& c) {
    if (!s_skipReal)  // (the editor's PLAY: it runs again, as after a reset scene)
        if (const std::string why = worldspawn::sceneBegin(); !why.empty()) logf("cutscene", "skip: START reset: %s", why.c_str());
    const std::vector<Step> list = std::move(s_skipAfter);
    s_skipAfter.clear();
    for (const Step& st : list)
        if (const Scene* sc = sceneOf(st)) {
            for (const Actor& a : sc->actors)
                if (const u32 obj = worldspawn::objectOfId(a.id); obj && moves(a)) putAt(obj, endPose(a));
            settleEvents(c, *sc, -1.0);
        }
    settleEnd();
    s_carry.clear();
    worldspawn::releasePuppets();
    logf("cutscene", "skip: %zu scene(s) settled after the reset", list.size());
}

void nextScene(Ctx& c) {
    if (s_run.at + 1 >= s_run.list.size()) return finish(false, "the last scene ended");
    startAt(c, s_run.at + 1);
}

void startAt(Ctx& c, size_t at) {
    s_run.at = at;
    const Step st = s_run.list[at];
    if (st.cut != s_run.cut) {  // (a new cutscene: the entrance cutscenes play one after another)
        if (s_run.cut != 0) {
            emit("cutscene_end", s_run.cut, false);
            if (s_run.phase == Phase::Off) return;  // (a handler stopped it)
        }
        s_run.cut = st.cut;
        emit("cutscene_start", st.cut);
        if (s_run.phase == Phase::Off) return;
    }
    const Scene* s = sceneOf(st);
    if (!s) {  // (deleted while the list played)
        logf("cutscene", "cutscene %d scene %d is gone: skipped", st.cut, st.scene);
        return nextScene(c);
    }
    if (s->reset) {
        s_carry.clear();  // (START reset: everything from its start again)
        // (the objects remade may get the dead ones' addresses: 2026-12-18)
        s_dead.clear();
        hyperReset();
        s_realReset = !worldspawn::scenePlaying();
        // the editor's PLAY: the placed objects back where they were placed; a real play (2026-12-18, the same as the
        // editor's): the level's saved objects placed again as at its start
        const std::string why = s_realReset ? worldspawn::realReset() : worldspawn::sceneEnd();
        if (why.empty()) {
            s_run.phase = Phase::Resetting;
            s_run.scene = 0;
            s_black = 1.0;
            logf("cutscene", "cutscene %d scene %d: START reset, the placed objects are made again%s", st.cut, st.scene,
                 s_realReset ? " (real play)" : "");
            return;
        }
        logf("cutscene", "cutscene %d scene %d: START reset: %s: continued", st.cut, st.scene, why.c_str());
    }
    applyMusic(c, *s);
    enterScene(c, st, withCarry(*s));
}

void begin(Ctx& c, std::vector<Step> list) {
    standIn(list);
    {  // (the placed objects it works on: their own paths wait for it, spline_path.cpp / group_ctrl.cpp)
        std::vector<u32> used;
        for (const Step& st : list)
            if (const Scene* s = sceneOf(st))
                for (const sg::Event& e : s->events)
                    if (e.id && e.id != sg::kTextRow && e.id != sg::kTargetRow)
                        for (const u32 m : idsOf(e.id))
                            if (std::find(used.begin(), used.end(), m) == used.end()) used.push_back(m);
        std::lock_guard lk(s_usedMu);
        s_usedIds = std::move(used);
        s_releasedIds.clear();
    }
    ext::cutsceneBegin();  // (tools put back what they moved: ext.h)
    s_skipAfter.clear();  // (a skip's settle still waiting: this playback takes over)
    s_dead.clear();
    s_frozenIds.clear();
    s_madeSpawns.clear();
    s_carry.clear();
    s_groupEase.clear();
    s_run = Run{};
    s_run.list = std::move(list);
    s_run.phase = Phase::Gap;  // (until the first scene shows: black)
    s_black = taking() ? 0.0 : 1.0;
    s_timers.clear();
    s_playing = true;
    s_holdPlayer = !taking();  // (a REC FLIGHT take: the player flies)
    s_skip = false;
    s_craft = pk32(gaddr::kPlayer);
    logf("cutscene", "playing %zu scene(s), from cutscene %d scene %d", s_run.list.size(), s_run.list.front().cut,
         s_run.list.front().scene);
    startAt(c, 0);
}

// ---- REC FLIGHT: the take (frame: takeFrame first) ---------------------------------------------------------------
// The player craft for a placed ship (its class's object file, objects\aicraft_<name>.json): a player craft of the
// same kind, or the TIE bomber / interceptor craft variants (on the TIE fighter). false: no flyable kind
bool craftOf(u32 obj, int& craft, std::string& variant) {
    const std::string f = lower(objects::classFileId(track::objectClass(obj)));
    const auto has = [&](const char* s) { return f.find(s) != std::string::npos; };
    variant.clear();
    if (has("tie_bomber") || has("tiebomber")) variant = "tie_bomber";
    else if (has("tie_interceptor") || has("tieinter")) variant = "tie_interceptor";
    if (!variant.empty()) {
        const variants::Variant* v = variants::get(variants::find(variant));
        if (!v) return false;
        craft = v->base;
        return true;
    }
    static const std::pair<const char*, int> kKinds[] = {
        {"vader_tie", 9}, {"tie_advanced", 9}, {"tie_fighter", 8}, {"xwing", 0}, {"x_wing", 0}, {"bwing", 1}, {"b_wing", 1},
        {"awing", 2}, {"a_wing", 2}, {"cloud_car", 3}, {"snow_speeder", 4}, {"snowspeeder", 4}, {"ywing", 5}, {"y_wing", 5},
        {"millennium_falcon", 6}, {"falcon", 6}, {"t16", 10}, {"skyhopper", 10}, {"shuttle", 11}, {"slave", 12}, {"naboo", 13}};
    for (const auto& [name, idx] : kKinds)
        if (has(name)) return craft = idx, true;
    return false;
}

// the recorded ship stays out of the play (a START reset scene makes it again: removed again)
void takeRemoveShip() {
    if (s_take.id && worldspawn::objectOfId(s_take.id)) worldspawn::despawnId(s_take.id);
}
// Until the countdown ends the play's objects stay as the scene starts them (2026-12-18: "everything starts awake
// with the 3 2 1 countdown"): every world.spawn object (a flight group's fighters too, and ones scripts make meanwhile)
// held asleep, then woken together as the scene's clock starts (takeWake)
void takeSleep() {
    for (const auto& [obj, cls] : worldspawn::spawnedObjects()) {
        std::vector<u32> all = worldspawn::flockMembers(obj);
        all.push_back(obj);
        for (const u32 o : all)
            if (guestPtr(o) && !worldspawn::asleep(o)) {
                worldspawn::setAsleep(o, true);
                s_take.slept.push_back(o);
            }
    }
}
void takeWake() {
    for (const u32 o : s_take.slept)
        if (worldspawn::asleep(o)) worldspawn::setAsleep(o, false);  // (asleep(): still the object it put to sleep)
    s_take.slept.clear();
}

// the player's fire while recording (each game frame, at scene time t): A held = one LASERS bar (FIRE how 0, 6 a
// second, the ship's own guns when it plays), each B press = one TORPEDO (how 2: the secondary; a bomber's bombs too)
void takeFireBar(double until) {
    Take& k = s_take;
    if (k.fireFrom < 0) return;
    sg::Event e;
    e.kind = sg::Kind::Fire, e.id = k.id, e.t = k.fireFrom, e.dur = std::max(0.1, until - k.fireFrom), e.how = 0, e.take = true;
    k.shots.push_back(e);
    k.fireFrom = -1;
}
void takeFire(double t) {
    Take& k = s_take;
    const u32 pad = s_recPad.load();
    const bool a = (pad & kButtonA) != 0, b = (pad & kButtonB) != 0;
    if (a && k.fireFrom < 0) k.fireFrom = t;
    if (!a) takeFireBar(t);
    if (b && !k.bWas) {
        sg::Event e;
        e.kind = sg::Kind::Fire, e.id = k.id, e.t = t, e.dur = 0.1, e.rate = 10, e.how = 2, e.take = true;
        k.shots.push_back(e);
    }
    k.bWas = b;
}
// a scene's take events of placed id (taken out: kept in out)
void takeShotsOut(Scene& sc, u32 id, std::vector<sg::Event>* out) {
    for (const sg::Event& e : sc.events)
        if (e.take && e.id == id && out) out->push_back(e);
    std::erase_if(sc.events, [&](const sg::Event& e) { return e.take && e.id == id; });
}
void takeShotsIn(Scene& sc, const std::vector<sg::Event>& shots) {
    for (const sg::Event& e : shots)
        if (const std::string why = addEvent(sc, e); !why.empty()) logf("cutscene", "REC FLIGHT: a shot not kept: %s", why.c_str());
}

// the samples become the ship's puppet track in the take's scene (the puppet it replaces kept for UNDO TAKE)
void storeTake() {
    Take& k = s_take;
    Scene* sc = sceneAt(k.at);
    if (!sc || k.keys.size() < 2) {
        logf("cutscene", "REC FLIGHT: nothing kept (%zu sample(s)%s)", k.keys.size(), sc ? "" : ", the scene is gone");
        return;
    }
    Undo u;
    u.at = k.at, u.id = k.id;
    Actor a;
    a.id = k.id;
    a.start = k.keys.front().p;
    a.track = std::move(k.keys);
    const double secs = a.track.back().t - a.track.front().t;
    const size_t n = a.track.size();
    const auto it = std::find_if(sc->actors.begin(), sc->actors.end(), [&](const Actor& x) { return x.id == k.id; });
    if (it != sc->actors.end()) a.keys = it->keys, a.keysMode = it->keysMode, u.had = true, u.prev = *it, *it = std::move(a);  // (its KEYFRAMES stay)
    else sc->actors.push_back(std::move(a));
    takeShotsOut(*sc, k.id, &u.prevShots);  // (the last take's shots go with its track)
    takeShotsIn(*sc, k.shots);
    logf("cutscene", "REC FLIGHT: %zu FIRE event(s) from the take", k.shots.size());
    std::erase_if(s_undo, [&](const Undo& x) { return x.id == u.id; });
    s_undo.push_back(std::move(u));
    logf("cutscene", "REC FLIGHT: cutscene %d scene %d: %s's track is the take: %zu samples, %.2f s%s", k.at.cut, k.at.scene,
         k.label.c_str(), n, secs, s_undo.back().had ? " (the one before kept for UNDO TAKE)" : "");
}

// REC PATH (2026-12-20: "a optional 'record path', same record key"; "move it ... into the specific path window.
// Its not unique to the cutscene mode"): the take's samples thinned to path nodes, only the line (no roll, no timing,
// no shots): a node each kPathStep of flying on straights, sooner where the heading has turned kPathTurn since the last
// node (never closer than kPathMinStep), and the last sample. If that is more than the path's point limit the spacing
// doubles until it fits. A new path in the take's editor group, named after the ship (rec_<ship>_N; from the view:
// rec_flight_N); riders and cutscene MOVE events use it like any other, the PATHS tools edit it.
constexpr double kPathStep = 500.0, kPathMinStep = 60.0, kPathTurn = 0.42;  // (units, units, radians ~24 deg)
std::vector<std::array<double, 3>> thinToPath(const std::vector<PKey>& keys, double step) {
    std::vector<std::array<double, 3>> out;
    if (keys.size() < 2) return out;
    auto at = [&](size_t i) { return std::array<double, 3>{keys[i].p.pos[0], keys[i].p.pos[1], keys[i].p.pos[2]}; };
    auto dist = [](const std::array<double, 3>& a, const std::array<double, 3>& b) {
        return std::sqrt((a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]));
    };
    // the heading at sample i: from a few samples back to a few ahead (a frame's step is too small and jittery)
    auto heading = [&](size_t i, std::array<double, 3>& d) {
        const size_t a = i >= 4 ? i - 4 : 0, b = std::min(keys.size() - 1, i + 4);
        const std::array<double, 3> p = at(a), q = at(b);
        const double l = dist(p, q);
        if (l < 1e-3) return false;
        d = {(q[0] - p[0]) / l, (q[1] - p[1]) / l, (q[2] - p[2]) / l};
        return true;
    };
    out.push_back(at(0));
    std::array<double, 3> dirAt{0, 0, 1};
    bool hasDir = heading(0, dirAt);
    double run = 0;
    for (size_t i = 1; i + 1 < keys.size(); i++) {
        run += dist(at(i - 1), at(i));
        std::array<double, 3> d;
        const bool hd = heading(i, d);
        bool drop = run >= step;
        if (!drop && hd && hasDir && run >= kPathMinStep) {
            const double c = std::clamp(d[0] * dirAt[0] + d[1] * dirAt[1] + d[2] * dirAt[2], -1.0, 1.0);
            drop = std::acos(c) >= kPathTurn;
        }
        if (!hasDir && hd) dirAt = d, hasDir = true;
        if (!drop) continue;
        out.push_back(at(i));
        run = 0;
        if (hd) dirAt = d;
    }
    // the end: the last sample (a node just before it, closer than kPathMinStep, gives way to it)
    const std::array<double, 3> last = at(keys.size() - 1);
    if (out.size() > 1 && dist(out.back(), last) < kPathMinStep) out.pop_back();
    if (dist(out.back(), last) > 1.0) out.push_back(last);
    return out;
}
void storePath() {
    Take& k = s_take;
    if (k.keys.size() < 2) {
        logf("cutscene", "REC PATH: nothing kept (%zu sample(s))", k.keys.size());
        return;
    }
    std::vector<std::array<double, 3>> pts;
    double step = kPathStep;
    for (int tries = 0; tries < 8; tries++, step *= 2.0)
        if ((pts = thinToPath(k.keys, step)).size() <= rt::splinepath::detail::kMaxPoints) break;
    std::string base;
    for (const char ch : k.id ? k.label : std::string())
        if (std::isalnum(static_cast<unsigned char>(ch))) base += char(std::tolower(static_cast<unsigned char>(ch)));
        else if (!base.empty() && base.back() != '_') base += '_';
    while (!base.empty() && base.back() == '_') base.pop_back();
    if (base.empty() || base.size() > 40) base = "flight";
    base = "rec_" + base;
    const std::string name = rt::splinepath::addPath(base, pts, k.group);
    if (name.empty()) {
        logf("cutscene", "REC PATH: no path made (%zu node(s); 64 paths is the most)", pts.size());
        return;
    }
    s_lastPath = name;
    logf("cutscene", "REC PATH: %s's flight -> path \"%s\": %zu nodes from %zu samples (%.2f s, node step %.0f)",
         k.label.c_str(), name.c_str(), pts.size(), k.keys.size(), k.keys.back().t - k.keys.front().t, step);
}

// the take ends (why: the log's): what it recorded is kept, the play stops, the level's craft goes back; the editor
// camera and selection come back once edit mode is (Ending)
void endTake(const char* why) {
    Take& k = s_take;
    if (k.phase == TakePhase::Off || k.phase == TakePhase::Ending) return;
    const bool recorded = k.phase == TakePhase::Recording;
    logf("cutscene", "REC FLIGHT: the take ends (%s)", why);
    k.phase = TakePhase::Ending;  // (before finish: the scene's end no longer counts as the take's)
    if (recorded) takeFireBar(k.keys.empty() ? 0.0 : k.keys.back().t);
    if (s_run.phase != Phase::Off) finish(false, why);
    s_freeze = false;  // (the countdown's)
    s_recOn = false, s_recHold = false, s_recCraft = 0, s_recShow = 0, s_recPad = 0;
    {
        std::lock_guard lk(s_recDrawMu);
        s_recLine.clear(), s_recNodes.clear(), s_recCamOk = false;
    }
    if (recorded) k.toPath ? storePath() : storeTake();
    k.keys.clear();
    playmode::setCraft(k.craftWas);
    variants::setLevel(k.variantWas);
    if (playmode::playing())
        if (const std::string w = playmode::requestStop(); !w.empty()) logf("cutscene", "REC FLIGHT: stop: %s", w.c_str());
    k.frames = 0, k.back = false;
}

// "" started (its test flight starts next frame), else why not. at.cut 0 (REC PATH only): no scene plays; id 0 (REC
// PATH only): flown from the editor view (its place and turn) as craftName, else the level's craft
std::string startTake(u32 id, const std::string& craftName, const Step& at, bool toPath, const std::string& group,
                      const std::string& stopKey) {
    if (s_take.phase != TakePhase::Off) return "a take is already running";
    if (!s_loaded || !playmode::editing()) return "only in a custom level's edit mode";
    if (worldspawn::scenePlaying()) return "stop PLAY SCENE first";
    if (s_run.phase != Phase::Off || !s_request.empty()) return "a cutscene is playing";
    if (at.cut > 0) {
        const Cut* cut = cutOf(at.cut);
        if (!cut || at.scene < 1 || size_t(at.scene) > cut->scenes.size()) return "no such scene";
    } else if (!toPath) {
        return "no such scene";
    }
    const u32 obj = id ? worldspawn::objectOfId(id) : 0;
    if (id && !obj) return "no placed object #" + std::to_string(id) + " here";
    if (!id && !toPath) return "no ship";
    Take k;
    if (!craftName.empty()) {
        if (const variants::Variant* v = variants::get(variants::find(craftName))) {
            k.craft = v->base, k.variant = v->id;
        } else {
            k.craft = craftswap::indexOf(craftName.c_str());
            if (k.craft < 0 || !craftswap::swappable(k.craft)) return "craft \"" + craftName + "\": not a player craft or variant";
        }
    } else if (!obj) {
        k.craft = playmode::craft(), k.variant = variants::level();  // (-1: the host level's own craft)
    } else if (!craftOf(obj, k.craft, k.variant)) {
        return objectLabel(id) + " is no ship a player can fly (give craft = ...)";
    }
    float pos[3];
    if (obj) {
        const Pose p = poseNow(obj);
        rotOf(p.q, k.rows);
        std::copy(p.pos, p.pos + 3, pos);
    } else {
        const cam::Pose v = cam::view();
        const double yaw = v.yaw * kPi / 180.0, pitch = v.pitch * kPi / 180.0;
        const double f[3] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
        double r[3], u[3];
        levelOf(f, r, u);
        for (int i = 0; i < 3; i++)
            k.rows[i] = float(r[i]), k.rows[3 + i] = float(u[i]), k.rows[6 + i] = float(f[i]), pos[i] = float(v.pos[i]);
    }
    std::copy(pos, pos + 3, k.pos);
    k.at = at, k.id = id, k.label = id ? objectLabel(id) : std::string("the view"), k.toPath = toPath;
    k.group = group.empty() ? std::string("level") : group;
    k.craftWas = playmode::craft(), k.variantWas = variants::level();
    k.view = cam::view();
    if (const u32 sel = cam::selected()) k.selId = worldspawn::placedId(double(sel));
    playmode::setCraft(k.craft);
    variants::setLevel(k.variant);
    playmode::Start st;
    st.hasPos = true, st.x = pos[0], st.y = pos[1], st.z = pos[2];
    if (const std::string why = playmode::requestPlay(&st, false); !why.empty()) {
        playmode::setCraft(k.craftWas);
        variants::setLevel(k.variantWas);
        return why;
    }
    k.phase = TakePhase::Starting;
    s_take = std::move(k);
    s_recOn = true;
    {
        std::lock_guard lk(s_recDrawMu);
        s_recLine.clear(), s_recNodes.clear(), s_recCamOk = false;
        s_recKey = stopKey.empty() ? std::string("End") : stopKey.substr(0, 24);
    }
    const char* flown = s_take.variant.empty() ? (s_take.craft >= 0 ? craftswap::displayName(s_take.craft) : "the level's craft")
                                               : s_take.variant.c_str();
    if (at.cut > 0)
        logf("cutscene", "REC %s: cutscene %d scene %d, %s flown as %s: the test flight starts", toPath ? "PATH" : "FLIGHT", at.cut,
             at.scene, s_take.label.c_str(), flown);
    else
        logf("cutscene", "REC PATH (%s): from %s, flown as %s: the test flight starts", s_take.group.c_str(), s_take.label.c_str(), flown);
    return "";
}

void takeFrame(Ctx& c) {
    Take& k = s_take;
    if (k.phase == TakePhase::Off) return;
    if (k.stop) {
        k.stop = false;
        endTake("stopped");
    }
    const u32 craft = pk32(gaddr::kPlayer);
    const double dt = rd32(gaddr::kGameState) == 2 ? 0.0 : std::clamp(s_clockStep, 0.0, kMaxStep);
    switch (k.phase) {
    case TakePhase::Starting:  // (the craft made, its files in, a variant's model on: then it goes to the ship's pose)
        if (++k.frames > 900) return endTake("the test flight never started");
        if (playmode::playing()) takeSleep();
        if (!playmode::playing() || !guestPtr(craft) || craftswap::busy() || (k.craft >= 0 && craftswap::currentIndex() != k.craft)) return;
        if (!playmode::placeCraft(c, k.rows, k.pos)) return;
        takeRemoveShip();
        k.obj = craft, k.left = kCountdown;
        k.phase = TakePhase::Countdown;
        s_freeze = true;  // (the world held as the free camera's Space holds it until "go": nothing moves or fires)
        s_recCraft = craft, s_recHold = true, s_recShow = 3;
        logf("cutscene", "REC FLIGHT: craft %08X at the ship's pose (%.1f %.1f %.1f): 3-2-1", craft, k.pos[0], k.pos[1], k.pos[2]);
        return;
    case TakePhase::Countdown:
        takeRemoveShip();
        takeSleep();
        if (!playmode::playing() || craft != k.obj) return endTake("the test flight stopped");
        k.left -= dt;
        s_recShow = std::max(1, int(std::ceil(k.left)));
        if (k.left > 0) return;
        s_recHold = false, s_recShow = -1, s_recT = 0.0;
        takeWake();
        k.phase = TakePhase::Recording;
        k.keys.clear();
        k.shots.clear();
        k.down = 0, k.fireFrom = -1, k.bWas = (s_recPad.load() & kButtonB) != 0, k.clock = 0;
        if (k.at.cut > 0) begin(c, std::vector<Step>{k.at});
        else s_freeze = false;  // (REC PATH alone: no scene; the world goes on as in a test flight)  // (enterScene sets the scene's own WORLD freeze: the countdown's goes)  // (the scene from 0, as PLAY THIS: taking() keeps the player flying)
        return;
    case TakePhase::Recording: {
        takeRemoveShip();
        if (k.at.cut > 0 && s_run.phase == Phase::Off) return endTake("the scene ended");
        if (!playmode::playing()) return endTake("the test flight stopped");
        if (craft != k.obj || !guestPtr(craft)) return endTake("the craft crashed (it was made again)");
        if (rd32(craft + 0x370) != 0) {  // (state 0: flying; not flying: dead or dying)
            if (++k.down >= 2) return endTake("the craft crashed");
            return;
        }
        k.down = 0;
        const Pose p = poseNow(craft);
        if (!k.keys.empty()) {
            const PKey& b = k.keys.back();
            const double dx = double(p.pos[0]) - b.p.pos[0], dy = double(p.pos[1]) - b.p.pos[1], dz = double(p.pos[2]) - b.p.pos[2];
            if (dx * dx + dy * dy + dz * dz > 800.0 * 800.0) return endTake("the craft crashed (it jumped)");
        }
        const double t = k.at.cut > 0 ? s_run.t : (k.clock += dt);
        if (k.keys.empty() || t > k.keys.back().t) k.keys.push_back(PKey{t, p});
        if (!k.toPath) takeFire(t);  // (a path keeps only the line)
        s_recT = t;
        if (k.toPath) {  // (the line drawn as it is flown: drawTake)
            camrig::Pose cp;
            const bool camOk = camrig::currentPose(cp);
            std::lock_guard lk(s_recDrawMu);
            s_recCam = cp, s_recCamOk = camOk;
            const std::array<float, 3> here{p.pos[0], p.pos[1], p.pos[2]};
            if (s_recLine.empty() || k.keys.size() % 3 == 1) s_recLine.push_back(here);
            else s_recLine.back() = here;
            if (k.keys.size() % 15 == 1) {
                s_recNodes.clear();
                for (const auto& n : thinToPath(k.keys, kPathStep)) s_recNodes.push_back({float(n[0]), float(n[1]), float(n[2])});
            }
        }
        return;
    }
    case TakePhase::Ending:  // (the play stops; edit mode back: the editor camera and selection after a few frames)
        if (playmode::playing()) {
            if (++k.frames > 600) logf("cutscene", "REC FLIGHT: the test flight did not stop"), s_take = Take{};
            return;
        }
        if (!playmode::editing()) {
            s_take = Take{};
            return;
        }
        if (!k.back) k.back = true, k.frames = 0;
        if (++k.frames < 10) return;
        cam::setView(k.view);
        if (k.selId)
            if (const u32 o = worldspawn::objectOfId(k.selId)) cam::select(o);
        variants::levelStart();
        logf("cutscene", "REC FLIGHT: back in edit mode");
        s_take = Take{};
        return;
    case TakePhase::Off: return;
    }
}

// the countdown's number, or REC and the scene's clock while recording (render thread)
void drawTake(ImDrawList* dl, float w, float h) {
    const int show = s_recShow.load();
    if (show == 0 || w <= 0.f || h <= 0.f) return;
    ImFont* font = ImGui::GetFont();
    const float k = h / 448.f;
    char text[32];
    if (show > 0) {
        std::snprintf(text, sizeof text, "%d", show);
        const float fs = 60.f * k;
        const ImVec2 sz = font->CalcTextSizeA(fs, 1e9f, 0.f, text);
        const ImVec2 at((w - sz.x) * 0.5f, (h - sz.y) * 0.4f);
        dl->AddText(font, fs, ImVec2(at.x + 2.f * k, at.y + 2.f * k), IM_COL32(0, 0, 0, 180), text);
        dl->AddText(font, fs, at, IM_COL32(255, 255, 255, 240), text);
        return;
    }
    std::string key;
    {  // a REC PATH take: the line flown so far (orange) and its nodes (white dots), in the game camera's view
        std::lock_guard lk(s_recDrawMu);
        key = s_recKey;
        if (s_recCamOk && s_recLine.size() > 1) {
            const float* m = s_recCam.m;
            const double ls = camrig::leftSign(), fov = s_recCam.fov > 0.5 && s_recCam.fov < 170.0 ? s_recCam.fov : camrig::gameFov();
            cam::View v;
            v.right = {m[0] * ls, m[1] * ls, m[2] * ls}, v.up = {m[3], m[4], m[5]}, v.fwd = {m[6], m[7], m[8]}, v.eye = {m[9], m[10], m[11]};
            v.th = std::tan((fov > 1.0 ? fov : 60.0) * kPi / 360.0), v.aspect = double(w) / h, v.w = w, v.h = h;
            auto at = [](const std::array<float, 3>& a) { return cam::V3{a[0], a[1], a[2]}; };
            const float lw = std::max(1.5f, 2.f * k);
            ImVec2 prev;
            bool hasPrev = false;
            for (const auto& q : s_recLine) {
                float x, y;
                const bool on = v.project(at(q), x, y);
                if (on && hasPrev) dl->AddLine(prev, ImVec2(x, y), IM_COL32(255, 150, 30, 220), lw);
                prev = ImVec2(x, y), hasPrev = on;
            }
            for (const auto& q : s_recNodes)
                if (float x, y; v.project(at(q), x, y)) {
                    dl->AddCircleFilled(ImVec2(x, y), 3.5f * k, IM_COL32(0, 0, 0, 160));
                    dl->AddCircleFilled(ImVec2(x, y), 2.5f * k, IM_COL32(255, 255, 255, 240));
                }
        }
    }
    // bottom middle: (blinking dot) REC 12.3 s   PRESS END TO STOP
    std::snprintf(text, sizeof text, "%.1f", s_recT.load());
    const std::string rec = lang::text("CUTSCENE_REC_CLOCK", {text});
    std::string hint = lang::text("CUTSCENE_REC_STOP_HINT", {key});
    for (char& ch : hint) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    const float fs = 13.f * k, hs = 10.f * k, r = 5.f * k, gap = 6.f * k, sep = 14.f * k;
    const ImVec2 ts = font->CalcTextSizeA(fs, 1e9f, 0.f, rec.c_str()), hz = font->CalcTextSizeA(hs, 1e9f, 0.f, hint.c_str());
    const float total = r * 2.f + gap + ts.x + sep + hz.x;
    const float x = (w - total) * 0.5f, y = h - 34.f * k - fs;
    dl->AddRectFilled(ImVec2(x - 10.f * k, y - 6.f * k), ImVec2(x + total + 10.f * k, y + fs + 6.f * k), IM_COL32(0, 0, 0, 120), 4.f * k);
    if ((SDL_GetTicks() / 500) % 2 == 0) dl->AddCircleFilled(ImVec2(x + r, y + fs * 0.5f), r, IM_COL32(230, 40, 40, 255));
    const float tx = x + r * 2.f + gap;
    dl->AddText(font, fs, ImVec2(tx + 1.f, y + 1.f), IM_COL32(0, 0, 0, 180), rec.c_str());
    dl->AddText(font, fs, ImVec2(tx, y), IM_COL32(255, 255, 255, 240), rec.c_str());
    const float hx = tx + ts.x + sep, hy = y + (fs - hs) * 0.5f;
    dl->AddText(font, hs, ImVec2(hx + 1.f, hy + 1.f), IM_COL32(0, 0, 0, 180), hint.c_str());
    dl->AddText(font, hs, ImVec2(hx, hy), IM_COL32(255, 200, 120, 230), hint.c_str());
}

void runTimers() {
    for (size_t i = 0; i < s_timers.size();) {
        if (s_timers[i].cut == s_run.cut && s_timers[i].scene == s_run.scene && s_timers[i].at <= s_run.t) {
            const lua::Callback cb = s_timers[i].fn;
            s_timers.erase(s_timers.begin() + std::ptrdiff_t(i));
            lua::call(cb, s_run.t);
            if (s_run.phase != Phase::Scene) return;  // (it stopped the cutscene)
            i = 0;
            continue;
        }
        i++;
    }
}

// ---- input: Esc (keyboard), B / START (controllers and the keys bound to them) -------------------------------------
aurora::input::EventResult onEvent(const aurora::input::InputEvent& e, void*) {
    using aurora::input::EventResult;
    using aurora::input::InputEvent;
    if (!s_playing.load() || s_recOn.load()) return EventResult::Pass;  // (a REC FLIGHT take: the keys fly the craft)
    if (const auto* k = e.payload.get_if<InputEvent::KeyChanged>()) {
        if (k->scancode == SDL_SCANCODE_ESCAPE) {
            if (k->pressed && !k->repeat) s_skip = true;
            return EventResult::Consume;
        }
    }
    return EventResult::Pass;
}
bool captures(const aurora::input::InputSource& src, void*) {
    return s_playing.load() && !s_recOn.load() && src.kind == aurora::input::InputSource::Kind::Keyboard;
}

}  // namespace detail

void init() {
    (void)aurora::input::register_layer({
        .label = "red_two.cutscene",
        .priority = aurora::input::kGameLayerPriority + 14,  // (over the free camera, under mod windows)
        .onEvent = onEvent,
        .capturesSource = captures,
        .pointerMode = [](void*) { return aurora::input::PointerMode::None; },
    });
}

int detail::startTimeline() {
    for (size_t i = 0; s_seq > 1 && i < s_cues.size(); i++)
        if (s_cues[i].first && s_cues[i].seq == s_seq) return int(i) + 2;
    return 1;
}
void oneSequence() { s_seq = s_seqs = 1, s_seqCut = 0, s_seqNew = false, s_missionAll = false; }
// cutscene.set_sequence: sequence n of count runs from here (playing: its START timeline once the player has control) or
// shows (editing: each has a START timeline to put events on; an empty one is not saved)
void setSequence(int n, int count, int cut) {
    const bool playing = playmode::playing();
    if (playing && n != s_seq) {
        s_seqNew = true;
        logf("cutscene", "mission graph: sequence %d of %d: sequence %d's timelines stop", n, count, s_seq);
    }
    s_seq = n, s_seqs = count, s_seqCut = cut;
    for (int m = 2; !playing && m <= count; m++) {
        if (std::any_of(s_cues.begin(), s_cues.end(), [&](const Cue& q) { return q.first && q.seq == m; })) continue;
        Cue q;
        q.seq = m, q.first = true;
        s_cues.push_back(std::move(q));
    }
}
// cutscene.drop_sequence: sequence n is deleted: its START timeline goes (n 1: the next one's becomes MISSION START), its
// other timelines go to the one before, the later sequences' move down one
void dropSequence(int n) {
    if (n == 1) {
        s_mission.events.clear();
        for (Cue& q : s_cues)
            if (q.first && q.seq == 2) s_mission.events.swap(q.scene.events);
    }
    const int gone = std::max(n, 2);
    std::erase_if(s_cues, [&](const Cue& q) { return q.first && q.seq == gone; });
    for (Cue& q : s_cues)
        if (q.seq > n || (q.seq == n && n > 1)) q.seq--;
    s_missionShow = 1;
}

void load(const std::string& levelDir) {
    if (s_run.phase != Phase::Off) finish(true, "a new level");
    s_standKept.clear(), s_standReq = {}, s_lost.clear(), s_lossCards.clear();
    s_cuts.clear();
    s_loaded = true;
    s_wasPlaying = false;
    s_mission = Scene{};
    s_missionT = -1;
    s_cues.clear();
    s_ffHits.clear();
    s_missionShow = 1;
    oneSequence();
    const fs::path dir = pathOf(levelDir) / "cutscenes";
    std::error_code ec;
    s_missionLua = fs::is_regular_file(pathOf(levelDir) / "scripts" / "mission.lua", ec);
    if (fs::is_regular_file(dir / "mission.json", ec)) {  // (the mission graph)
        const json j = readJson(dir / "mission.json");
        if (j.is_object()) {
            s_mission = sceneFromJson(j);
            s_missionAll = j.value("every_sequence", false);
            const auto seqOf = [](const json& q) { return std::clamp(q.value("seq", 0), 0, 99); };
            if (const auto sq = j.find("on_sequence_start"); sq != j.end() && sq->is_array())
                for (const json& q : *sq) {
                    if (!q.is_object() || seqOf(q) < 2) continue;
                    if (std::any_of(s_cues.begin(), s_cues.end(), [&](const Cue& o) { return o.first && o.seq == seqOf(q); })) continue;
                    Cue c;
                    c.seq = seqOf(q), c.first = true;
                    json ev = json::object();
                    ev["events"] = q.contains("events") ? q["events"] : json::array();
                    c.scene = sceneFromJson(ev);
                    s_cues.push_back(std::move(c));
                }
            if (const auto od = j.find("on_damage"); od != j.end() && od->is_array())
                for (const json& q : *od) {
                    if (!q.is_object() || !q.value("id", 0u)) continue;
                    Cue c;
                    c.id = q.value("id", 0u);
                    c.seq = seqOf(q);
                    c.pct = std::clamp(q.value("health", 50), 0, 99);
                    json ev = json::object();
                    ev["events"] = q.contains("events") ? q["events"] : json::array();
                    c.scene = sceneFromJson(ev);
                    s_cues.push_back(std::move(c));
                }
            if (const auto wd = j.find("on_wave_destroyed"); wd != j.end() && wd->is_array())
                for (const json& q : *wd) {
                    if (!q.is_object() || q.value("wave", 0) < 1) continue;
                    Cue c;
                    c.wave = std::clamp(q.value("wave", 1), 1, 99);
                    c.seq = seqOf(q);
                    json ev = json::object();
                    ev["events"] = q.contains("events") ? q["events"] : json::array();
                    c.scene = sceneFromJson(ev);
                    // one timeline per wave (2026-12-11: older files have several, the WHEN list showed them all):
                    // a later one's events join the first's, the same event twice (kind, line, cutscene, words) once
                    const auto same = std::find_if(s_cues.begin(), s_cues.end(), [&](const Cue& o) { return o.wave == c.wave && !o.cw && o.seq == c.seq; });
                    if (same == s_cues.end()) {
                        s_cues.push_back(std::move(c));
                        continue;
                    }
                    for (const sg::Event& e : c.scene.events)
                        if (same->scene.events.size() < kMaxEvents && std::none_of(same->scene.events.begin(), same->scene.events.end(), [&](const sg::Event& o) {
                                return o.kind == e.kind && o.line == e.line && o.shot == e.shot && o.text == e.text;
                            }))
                            same->scene.events.push_back(e);
                    logf("cutscene", "mission graph: a second ON WAVE %d DESTROYED timeline joined the first (saved as one)", c.wave);
                }
            if (const auto cwj = j.find("on_challenge_wave"); cwj != j.end() && cwj->is_array())
                for (const json& q : *cwj) {  // (ON CHALLENGE WAVE n START / END, 2026-12-18)
                    if (!q.is_object() || q.value("wave", 0) < 1) continue;
                    Cue c;
                    c.wave = std::clamp(q.value("wave", 1), 1, 99);
                    c.cw = q.value("at", std::string("start")) == "end" ? 2 : 1;
                    c.seq = seqOf(q);
                    if (std::any_of(s_cues.begin(), s_cues.end(), [&](const Cue& o) { return o.wave == c.wave && o.cw == c.cw && o.seq == c.seq; })) continue;
                    json ev = json::object();
                    ev["events"] = q.contains("events") ? q["events"] : json::array();
                    c.scene = sceneFromJson(ev);
                    s_cues.push_back(std::move(c));
                }
            if (const auto ad = j.find("on_all_destroyed"); ad != j.end() && ad->is_array())
                for (const json& q : *ad) {  // (ON ALL DESTROYED, 2026-12-18: {"ids": [...], "events": [...]})
                    if (!q.is_object()) continue;
                    Cue c;
                    c.allOf = true;
                    c.seq = seqOf(q);
                    if (const auto ids = q.find("ids"); ids != q.end() && ids->is_array())
                        for (const json& i : *ids)
                            if (i.is_number_unsigned() && i.get<u32>() && c.all.size() < 32 &&
                                std::find(c.all.begin(), c.all.end(), i.get<u32>()) == c.all.end())
                                c.all.push_back(i.get<u32>());
                    json ev = json::object();
                    ev["events"] = q.contains("events") ? q["events"] : json::array();
                    c.scene = sceneFromJson(ev);
                    s_cues.push_back(std::move(c));
                }
            if (const auto ol = j.find("on_objective_lost"); ol != j.end() && ol->is_array())
                for (const json& q : *ol) {  // (ON OBJECTIVE LOST, 2026-12-23)
                    if (!q.is_object() || q.value("card", 0) < 1 || q.value("lost", 0) < 1) continue;
                    Cue c;
                    c.card = q.value("card", 0), c.lost = std::clamp(q.value("lost", 1), 1, 999);
                    c.seq = seqOf(q);
                    json ev = json::object();
                    ev["events"] = q.contains("events") ? q["events"] : json::array();
                    c.scene = sceneFromJson(ev);
                    s_cues.push_back(std::move(c));
                }
            if (const auto ob = j.find("on_objectives_done"); ob != j.end())  // (one, 2026-12-18; a list: one a sequence)
                for (const json& q : ob->is_array() ? *ob : json::array({*ob})) {
                    if (!q.is_object()) continue;
                    if (std::any_of(s_cues.begin(), s_cues.end(), [&](const Cue& o) { return o.objs && o.seq == seqOf(q); })) continue;
                    Cue c;
                    c.objs = true;
                    c.seq = seqOf(q);
                    json ev = json::object();
                    ev["events"] = q.contains("events") ? q["events"] : json::array();
                    c.scene = sceneFromJson(ev);
                    s_cues.push_back(std::move(c));
                }
            if (const auto ff = j.find("on_friendly_fire"); ff != j.end() && ff->is_array())
                for (const json& q : *ff) {
                    if (!q.is_object()) continue;
                    Cue c;
                    c.ff = true;
                    c.id = q.value("id", 0u);
                    c.seq = seqOf(q);
                    c.again = std::clamp(q.value("again", 0), 0, 600);
                    json ev = json::object();
                    ev["events"] = q.contains("events") ? q["events"] : json::array();
                    c.scene = sceneFromJson(ev);
                    s_cues.push_back(std::move(c));
                }
        } else {
            logf("cutscene", "%s is not a JSON object: left out (and left as it is)", utf8Of(dir / "mission.json").c_str());
        }
        logf("cutscene", "mission graph: %zu event(s), %zu ON DAMAGE / ON FRIENDLY FIRE timeline(s)", s_mission.events.size(), s_cues.size());
    }
    std::vector<std::pair<int, json>> oldScenes;  // step 1's scene_NN.json files
    if (fs::is_directory(dir, ec))
        for (const fs::directory_entry& e : fs::directory_iterator(dir, ec)) {
            if (!e.is_regular_file(ec)) continue;
            const std::string file = utf8Of(e.path().filename());
            const int n = numberOf(file, "cutscene_"), old = numberOf(file, "scene_");
            if (n <= 0 && old <= 0) continue;
            const json j = readJson(e.path());
            if (j.is_discarded() || !j.is_object()) {
                logf("cutscene", "%s is not a JSON object: left out (and left as it is)", utf8Of(e.path()).c_str());
                continue;
            }
            if (n > 0 && findCut(n) < 0) s_cuts.push_back(cutFromJson(j, n));
            if (old > 0) oldScenes.emplace_back(old, j);
        }
    if (!oldScenes.empty()) {
        // step 1 kept one file per scene: they become cutscene 1 (or the next free number), in their numbers' order;
        // SAVE writes the cutscene's file and removes the scene_NN.json files
        std::sort(oldScenes.begin(), oldScenes.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
        Cut k;
        k.n = findCut(1) < 0 ? 1 : nextNumber();
        for (const auto& [old, j] : oldScenes) k.scenes.push_back(sceneFromJson(j));
        logf("cutscene", "%zu scene file(s) of the old kind made cutscene %d (SAVE writes it as %s)", oldScenes.size(), k.n,
             fileName(k.n).c_str());
        s_cuts.push_back(std::move(k));
    }
    std::sort(s_cuts.begin(), s_cuts.end(), [](const Cut& a, const Cut& b) { return a.n < b.n; });
    s_edit = s_cuts.empty() ? 0 : s_cuts.front().n;
    pushShots();
    logf("cutscene", "%zu cutscene(s) loaded from %s", s_cuts.size(), utf8Of(dir).c_str());
}

// ---- TRIM (2026-12-08: no RECORD; a new scene is 10 s, +10s adds 10; "whatever is left that isn't part of the
// scene gets trimmed to 5s to the fade"): the editor's PLAY THIS / PLAY ALL and SAVE (cutscene.trim) ----------------
constexpr double kTrimTail = 5.0;
// when the scene's last content ends: its events (a bar's end), a riding SPAWN's ride, its tracks, a target riding its
// path at a speed; a target path fitted to the scene (speed 0) fills it
double contentEnd(const Scene& s) {
    double end = 0;
    for (const sg::Event& e : s.events) {
        double t = e.t + (e.bar() ? e.dur : 0.0);
        if (e.kind == sg::Kind::Spawn && e.ride && e.speed > 0 && !e.path.empty())
            if (const double len = splinepath::pathLength(e.path, nullptr); len > 0) t += len / e.speed;
        end = std::max(end, t);
    }
    for (const Actor& a : s.actors) {
        if (!a.track.empty()) end = std::max(end, trackTo(a));
        if (!a.head.empty()) end = std::max(end, a.head.back().t);
        if (!a.keys.empty()) end = std::max(end, a.keys.back().t);
    }
    if (!s.camTrack.empty()) end = std::max(end, s.camTrack.back().t);
    if (s.target.on && !s.target.path.empty() && !s.target.follow) {
        const double len = splinepath::pathLength(s.target.path, nullptr);
        if (s.target.speed <= 0) end = s.length;
        else if (len > 0) end = std::max(end, len / s.target.speed);
    }
    return end;
}
// more than kTrimTail after its content: its length := the content's end + kTrimTail (the fade out sits in it). Never
// longer; a scene with no events keeps its length. true: trimmed
bool trimScene(Scene& s) {
    if (s.events.empty()) return false;
    const double to = std::clamp(std::ceil((contentEnd(s) + kTrimTail) * 10.0 - 1e-6) / 10.0, kMinLength, kMaxLength);
    if (to >= s.length) return false;
    s.length = to;
    return true;
}

void unload() {
    if (s_run.phase != Phase::Off) finish(true, "the level ended");
    s_take = Take{};  // (REC FLIGHT: a take and its UNDO go with the level)
    s_recOn = false, s_recHold = false, s_recCraft = 0, s_recShow = 0, s_freeze = false;
    s_undo.clear();
    if (!s_loaded) return;
    s_cuts.clear();
    s_edit = 0;
    s_loaded = false;
    s_wasPlaying = false;
    s_mission = Scene{};
    s_missionT = -1;
    s_cues.clear();
    s_ffHits.clear();
    s_missionShow = 1;
    oneSequence();
    pushShots();  // (no scene cameras left over in the next mission)
}

std::string save(const std::string& levelDir) {
    if (!s_loaded) return "";
    standBack();  // (never a stand-in's ids in the file)
    const fs::path dir = pathOf(levelDir) / "cutscenes";
    std::error_code ec;
    // the files of cutscenes that are gone, and step 1's scene_NN.json files (in the cutscene files now)
    if (fs::is_directory(dir, ec))
        for (const fs::directory_entry& e : fs::directory_iterator(dir, ec)) {
            const std::string file = utf8Of(e.path().filename());
            const int n = numberOf(file, "cutscene_");
            if ((n > 0 && findCut(n) < 0) || numberOf(file, "scene_") > 0) fs::remove(e.path(), ec);
        }
    // the mission graph: cutscenes\mission.json ({"events": [...]}, as a scene's), none when it has no events
    const auto unused = [](const Cue& q) { return q.first && q.scene.events.empty() && q.scene.otherEvents.empty(); };
    if (s_mission.events.empty() && s_mission.otherEvents.empty() && std::all_of(s_cues.begin(), s_cues.end(), unused)) {
        fs::remove(dir / "mission.json", ec);
    } else {
        fs::create_directories(dir, ec);
        json full = sceneToJson(s_mission), j = json::object();
        j["events"] = full["events"];
        json od = json::array(), ff = json::array(), wd = json::array(), cwd = json::array(), ad = json::array(), ob = json::array(),
             sq = json::array(), ol = json::array();
        for (const Cue& q : s_cues) {
            if (unused(q)) continue;
            const json qs = sceneToJson(q.scene);
            json o = {{"events", qs.contains("events") ? qs["events"] : json::array()}};
            if (q.seq) o["seq"] = q.seq;
            if (q.first) sq.push_back(o);
            else if (q.allOf) o["ids"] = q.all, ad.push_back(o);
            else if (q.objs) ob.push_back(o);
            else if (q.lost) o["card"] = q.card, o["lost"] = q.lost, ol.push_back(o);
            else if (q.wave && q.cw) o["wave"] = q.wave, o["at"] = q.cw == 2 ? "end" : "start", cwd.push_back(o);
            else if (q.wave) o["wave"] = q.wave, wd.push_back(o);
            else if (q.ff) o["id"] = q.id, o["again"] = q.again, ff.push_back(o);
            else o["id"] = q.id, o["health"] = q.pct, od.push_back(o);
        }
        if (s_missionAll) j["every_sequence"] = true;
        if (!sq.empty()) j["on_sequence_start"] = sq;
        if (!od.empty()) j["on_damage"] = od;
        if (!ff.empty()) j["on_friendly_fire"] = ff;
        if (!wd.empty()) j["on_wave_destroyed"] = wd;
        if (!cwd.empty()) j["on_challenge_wave"] = cwd;
        if (!ad.empty()) j["on_all_destroyed"] = ad;
        if (!ol.empty()) j["on_objective_lost"] = ol;
        if (!ob.empty()) j["on_objectives_done"] = ob.size() == 1 ? ob[0] : ob;
        const fs::path file = dir / "mission.json", tmp = dir / "mission.json.saving";
        {
            std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
            if (!o) return "mission.json can't be written";
            o << j.dump(2) << "\n";
            if (!o) return "mission.json could not be written fully";
        }
        fs::rename(tmp, file, ec);
        if (ec) {
            fs::remove(tmp, ec);
            return "mission.json could not be replaced";
        }
        s_mission.file = j;
        logf("cutscene", "mission graph: %zu event(s), %zu ON DAMAGE / ON FRIENDLY FIRE / ON WAVE timeline(s) saved", s_mission.events.size(), s_cues.size());
    }
    if (s_cuts.empty()) {
        if (fs::is_directory(dir, ec) && fs::is_empty(dir, ec)) fs::remove(dir, ec);
        return "";
    }
    fs::create_directories(dir, ec);
    if (!fs::is_directory(dir, ec)) return "the cutscenes folder can't be made";
    for (Cut& k : s_cuts) {
        const json j = cutToJson(k);
        const fs::path file = dir / fileName(k.n), tmp = dir / (fileName(k.n) + ".saving");
        {
            std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
            if (!o) return fileName(k.n) + " can't be written";
            o << j.dump(2) << "\n";
            if (!o) return fileName(k.n) + " could not be written fully";
        }
        fs::rename(tmp, file, ec);
        if (ec) {
            fs::remove(tmp, ec);
            return fileName(k.n) + " could not be replaced";
        }
        k.file = j;
        k.file.erase("scenes");
        for (size_t i = 0; i < k.scenes.size(); i++) k.scenes[i].file = j["scenes"][i];
    }
    logf("cutscene", "%zu cutscene(s) saved in %s", s_cuts.size(), utf8Of(dir).c_str());
    return "";
}

void setClockStep(double gameSeconds) { s_clockStep = gameSeconds; }
void stateLoaded() { s_stateLoaded = true; }
bool freezesWorld() { return s_freeze.load(); }
bool playing() { return s_playing.load(); }
std::vector<u32> scenePilots() {
    std::vector<u32> rows;
    {
        std::lock_guard lk(s_viewPilotsMu);
        rows = s_viewPilots;
    }
    std::vector<u32> out;
    for (const u32 id : rows)
        for (const u32 m : idsOf(id)) out.push_back(m);  // (a GROUP row: its members)
    return out;
}
bool uses(u32 id) {
    std::lock_guard lk(s_usedMu);
    return id && std::find(s_usedIds.begin(), s_usedIds.end(), id) != s_usedIds.end();
}
bool froze(u32 obj) {
    return !s_frozenIds.empty() && std::find(s_frozenIds.begin(), s_frozenIds.end(), worldspawn::placedId(double(obj))) != s_frozenIds.end();
}
bool holdsPlayer(u32 craft) { return s_holdPlayer.load() && craft && craft == s_craft.load(); }
bool recording() { return s_recOn.load(); }
std::string recordPath(u32 id, const std::string& craft, const std::string& group, const std::string& stopKey) {
    return startTake(id, craft, Step{0, 0}, true, group, stopKey);
}
bool recordingPath() { return s_recOn.load() && s_take.toPath; }
bool stopRecording() {
    if (s_take.phase == TakePhase::Off || s_take.phase == TakePhase::Ending) return false;
    s_take.stop = true;
    return true;
}
std::string lastRecordedPath() {
    return s_lastPath.empty() || rt::splinepath::pathLength(s_lastPath) < 0 ? std::string() : s_lastPath;
}
bool recordHolds(u32 craft) { return s_recHold.load() && craft && craft == s_recCraft.load(); }
bool recordShields(u32 craft) { return s_recOn.load() && craft && craft == s_recCraft.load(); }
double fade() {
    if (s_playing.load()) return s_black.load();
    const double from = s_backFrom.load();
    if (from <= 0) return 0.0;
    const double k = double(SDL_GetTicks() - s_backStart.load()) / 1000.0 / kBackFade;
    if (k >= 1.0) {
        s_backFrom = 0.0;
        return 0.0;
    }
    return from * (1.0 - k);
}

// ---- the scene graph's data: scenes by place, object labels, events made ready -----------------------------------
Scene* sceneAt(const Step& st) {
    if (st.cut == kMissionCut) {
        if (st.scene == 1) return &s_mission;
        return st.scene >= 2 && size_t(st.scene - 2) < s_cues.size() ? &s_cues[size_t(st.scene - 2)].scene : nullptr;
    }
    Cut* k = cutOf(st.cut);
    return k && st.scene >= 1 && size_t(st.scene) <= k->scenes.size() ? &k->scenes[size_t(st.scene - 1)] : nullptr;
}
// "AT-ST #3", "TIE FIGHTER x3 #5" (a flight group), "#4 (gone)"
std::string objectLabel(u32 id) {
    if (sg::groupRow(id)) {  // "GROUP CONVOY (4)"
        std::vector<groupctl::Spot> spots;
        std::string name = groupName(id);
        const bool there = groupctl::members(name, spots);
        for (char& ch : name) ch = char(std::toupper(u8(ch)));
        return "GROUP " + name + (there ? " (" + std::to_string(spots.size()) + ")" : " (gone)");
    }
    u32 group = 0;
    const std::vector<u32> objs = worldspawn::objectsOfId(id, &group);
    char b[96];
    if (objs.empty()) {
        std::snprintf(b, sizeof b, "#%u (gone)", id);
        return b;
    }
    const int sc = worldspawn::spawnedClass(group);
    const u32 cls = sc > 0 && sc != 0x87 ? u32(sc) : track::objectClass(objs.front());
    std::string name = group == objs.front() ? skins::nameOf(objs.front()) : std::string();  // (a custom entity's model)
    if (name.empty()) name = objects::className(cls);
    if (name.empty()) name = "object";
    for (char& ch : name) ch = char(std::toupper(u8(ch)));
    if (group != objs.front()) name += " x" + std::to_string(objs.size());
    std::snprintf(b, sizeof b, "%s #%u", name.c_str(), id);
    return b;
}

// an event made ready for a scene: "" or why not. A MOVE with no length gets its path's time (open; a loop: 10 s).
// a new SPAWN's placed id: above every cutscene's SPAWNs so far (and above sg::kSpawnIds)
u32 nextSpawnId() {
    u32 top = sg::kSpawnIds;
    for (const Cut& k : s_cuts)
        for (const Scene& sc : k.scenes)
            for (const sg::Event& e : sc.events)
                if (e.kind == sg::Kind::Spawn) top = std::max(top, e.id);
    for (const sg::Event& e : s_mission.events)
        if (e.kind == sg::Kind::Spawn) top = std::max(top, e.id);
    for (const Cue& q : s_cues)
        for (const sg::Event& e : q.scene.events)
            if (e.kind == sg::Kind::Spawn) top = std::max(top, e.id);
    return top + 1;
}
std::string readyEvent(sg::Event& e) {
    if (e.kind == sg::Kind::TargetMove) {
        e.id = sg::kTargetRow;
        if (e.at) e.path.clear();  // (onto an object: no path)
        else if (splinepath::pathLength(e.path, nullptr) < 0) return "no path named \"" + e.path + "\"";
        if (!(e.dur > 0)) e.dur = 3.0;
    }
    switch (e.kind) {
    case sg::Kind::Text:
        e.id = sg::kTextRow;
        e.how = std::clamp(e.how, 0, 2);
        if (e.text.size() > 500) e.text.resize(500);
        if (e.speaker.size() > 40) e.speaker.resize(40);
        e.colour &= 0xFFFFFFu, e.speakerColour &= 0xFFFFFFu;
        e.size = std::isfinite(e.size) ? std::clamp(e.size, 0.5, 4.0) : 1.2;
        e.fade = std::isfinite(e.fade) ? std::clamp(e.fade, 0.0, 3.0) : 0.3;
        if (!(e.dur > 0)) e.dur = 3.0;
        break;
    case sg::Kind::Cut:
        e.id = 0;
        if (e.shot < 1) return "CUT: to which scene's camera (shot = its number)";
        break;
    case sg::Kind::Music:  // (the mission graph's; "" until its song is picked)
        e.id = sg::kTextRow;
        e.fade = std::isfinite(e.fade) ? std::clamp(e.fade, 0.0, 5.0) : 0.5;
        if (!e.text.empty() && !songNamed(e.text)) return "MUSIC: no song called \"" + e.text + "\" (music.name)";
        break;
    case sg::Kind::Win:
    case sg::Kind::Lose:
    case sg::Kind::Wave:
    case sg::Kind::Call: e.id = sg::kTextRow; break;  // (SEND WAVE / CALL: "" until one is picked)
    case sg::Kind::Objective:
        e.id = sg::kTextRow;
        if (e.shot < 1 || e.shot > level::kObjectives) return "OBJECTIVE: which one (objective = 1 - 5)";
        e.how = std::clamp(e.how, 0, 2);
        break;
    case sg::Kind::PlayCut:
        e.id = sg::kTextRow;
        if (e.shot < 1) return "PLAY CUTSCENE: which cutscene (its number)";
        break;
    case sg::Kind::Shake:
        e.id = 0;
        e.how = std::clamp(e.how, 0, 2);
        e.strength = std::isfinite(e.strength) ? std::clamp(e.strength, 0.1, e.how == 2 ? 3.0 : 15.0) : 1.5;
        if (!(e.dur > 0)) e.dur = e.how == 2 ? 5.0 : 1.0;
        break;
    case sg::Kind::Zoom:
        e.id = 0;
        e.fov = std::isfinite(e.fov) && e.fov > 0 ? std::clamp(e.fov, 3.0, 120.0) : 0.0;
        e.fit = std::isfinite(e.fit) && e.fit > 0 ? std::clamp(e.fit, 0.05, 1.0) : 0.0;
        if (e.fit > 0) e.fov = 0.0;
        else e.at = 0;
        e.look = e.fit > 0 && e.look == 1 ? 1 : 0;  // (TURN TO IT: only a FIT)
        if (!(e.dur > 0)) e.dur = 2.0;
        break;
    case sg::Kind::CamPath:
        e.id = 0;
        e.look = e.look == 2 ? 2 : 0;
        if (splinepath::pathLength(e.path, nullptr) < 0) return "no path named \"" + e.path + "\"";
        if (!(e.dur > 0)) e.dur = 5.0;
        break;
    case sg::Kind::CamChase:
        e.id = 0;
        if (!e.at) return "CHASE: which object or flight group it flies with (follow)";
        e.look = std::clamp(e.look, 0, 2);
        e.smooth = std::isfinite(e.smooth) ? std::clamp(e.smooth, 0.0, 1.0) : 0.3;
        for (double& v : e.off)
            if (!std::isfinite(v)) v = 0.0;
        if (!(e.dur > 0)) e.dur = 5.0;
        break;
    case sg::Kind::Spawn:
        if (!e.unit) return "SPAWN: which unit (its class)";
        if (e.id <= sg::kSpawnIds) e.id = nextSpawnId();
        e.count = std::clamp(e.count, 1, 12);
        if (!e.path.empty() && splinepath::pathLength(e.path, nullptr) < 0) return "no path named \"" + e.path + "\"";
        for (double& v : e.pos)
            if (!std::isfinite(v)) v = 0;
        if (!std::isfinite(e.yaw)) e.yaw = 0;
        break;
    default: break;
    }
    if (!e.id && !sg::noObject(e.kind)) return "no object";
    e.t = std::isfinite(e.t) ? std::clamp(e.t, 0.0, kMaxLength) : 0.0;
    e.speed = std::isfinite(e.speed) ? std::clamp(e.speed, 0.0, 20000.0) : 0.0;
    e.rate = std::isfinite(e.rate) ? std::clamp(e.rate, 0.5, 30.0) : 6.0;
    if (e.kind == sg::Kind::Voice || e.kind == sg::Kind::Sound) {
        e.id = sg::kTextRow;
        e.line = std::clamp(e.line, 0, e.kind == sg::Kind::Voice ? 3947 : r2const::kSoundCount - 1);
        e.volume = std::clamp(e.volume, 0, 127);
    }
    if (e.kind == sg::Kind::Spin) {
        e.how = 0;
        for (double& d : e.spin) d = std::isfinite(d) ? std::clamp(d, -1440.0, 1440.0) : 0.0;
    } else if (e.kind == sg::Kind::Fire) {
        e.how = std::clamp(e.how, 0, 2);  // (LASERS / ION / TORPEDO)
    } else if (e.kind != sg::Kind::Text && !(e.kind == sg::Kind::Shake && e.how == 2)) e.how = e.how == 1 ? 1 : 0;
    if (e.kind == sg::Kind::Move) {
        bool closed = false;
        const double len = splinepath::pathLength(e.path, &closed);
        if (len < 0) return "no path named \"" + e.path + "\"";
        if (!(e.dur > 0)) e.dur = closed ? 10.0 : std::max(0.5, std::round(len / moveSpeed(e, worldspawn::objectOfId(e.id)) * 10.0) / 10.0);
    }
    if (e.action()) {
        if (!e.path.empty() && splinepath::pathLength(e.path, nullptr) < 0) return "no path named \"" + e.path + "\"";
        if (e.kind == sg::Kind::Drop && e.how == 1 && e.path.empty()) return "a FLY-BY DROP needs a path (its end: where)";
        if (!(e.dur > 0)) e.dur = e.kind == sg::Kind::Land ? 4.0 : e.kind == sg::Kind::TakeOff ? 3.0 : e.how == 1 ? 10.0 : 14.0;
    }
    e.height = e.action() && std::isfinite(e.height) ? std::clamp(e.height, -100000.0, 100000.0) : std::numeric_limits<double>::quiet_NaN();
    if ((e.kind == sg::Kind::Fire || e.kind == sg::Kind::Action) && e.at == e.id) e.at = 0;
    if (e.kind == sg::Kind::Action && e.opts.size() > 255) e.opts.resize(255);
    e.dur = std::isfinite(e.dur) ? std::clamp(e.dur, 0.1, kMaxLength) : 1.0;
    return "";
}
// adds e to s: "" (index: its place, from 0) or why not
std::string addEvent(Scene& s, sg::Event e, size_t* index) {
    if (s.events.size() >= kMaxEvents) return "256 events in a scene at most";
    if (const std::string why = readyEvent(e); !why.empty()) return why;
    chaseOffset(s, e);
    e.key = ++s_eventKey;
    s.events.push_back(e);
    if (index) *index = s.events.size() - 1;
    logf("cutscene", "event added: %s, object %u at %.1f s", sg::kindName(e.kind), e.id, e.t);
    return "";
}
// cutscene.set_scene{target = "here"}: the scene's target goes where the view looks (targetHereFrame, the next frame)
Step s_targetHere{0, 0};
// where the view looks (camera_api.h): the ground the view's line meets, else 300 ahead
void viewPoint(Ctx& c, double out[3]) {
    const cam::Pose v = cam::view();
    const double yaw = v.yaw * kPi / 180.0, pitch = v.pitch * kPi / 180.0;
    const double dir[3] = {std::sin(yaw) * std::cos(pitch), std::sin(pitch), std::cos(yaw) * std::cos(pitch)};
    for (int k = 0; k < 3; k++) out[k] = v.pos[k] + dir[k] * 300.0;
    if (dir[1] > -0.02) return;
    for (double d = 25.0; d <= 20000.0; d += 25.0) {
        const double x = v.pos[0] + dir[0] * d, y = v.pos[1] + dir[1] * d, z = v.pos[2] + dir[2] * d;
        if (double gy; worldspawn::groundHeight(c, x, z, gy) && y <= gy) {
            out[0] = x, out[1] = gy, out[2] = z;
            return;
        }
    }
}
void targetHereFrame(Ctx& c) {
    if (!s_targetHere.scene) return;
    if (Scene* sc = sceneAt(s_targetHere)) {
        viewPoint(c, sc->target.pos);
        sc->target.on = true;
        logf("cutscene", "cutscene %d scene %d: target at (%.0f, %.0f, %.0f)", s_targetHere.cut, s_targetHere.scene,
             sc->target.pos[0], sc->target.pos[1], sc->target.pos[2]);
    }
    s_targetHere = Step{0, 0};
}

void objectDestroyed(u32 obj) {
    if (s_run.phase != Phase::Off && obj && !dead(obj) && s_dead.size() < 4096) s_dead.push_back(obj);
    std::erase_if(s_posed, [&](const Posed& h) { return h.obj == obj; });
    if (s_run.phase == Phase::Off || !guestPtr(obj)) return;
    // (2026-12-22: a destroyed TIE's fireball "just sits in 1 spot instead of spiraling out") a fighter falls along its
    // velocity +0xB4: its Damage, which called us and goes on after, turns and scales it into the fall (OBJtie*::Damage
    // 7FCF70A4, 7FCDF6B0). The scene moves it by its pose, so that was 0: given the speed the scene flew it at
    const auto it = std::find_if(s_flown.begin(), s_flown.end(), [&](const Flown& f) { return f.obj == obj; });
    if (it != s_flown.end() && it->vt == pk32(obj + 0x80) && it->flies) {
        const double v = std::sqrt(it->vel[0] * it->vel[0] + it->vel[1] * it->vel[1] + it->vel[2] * it->vel[2]);
        if (v >= 1.0) {
            for (u32 i = 0; i < 3; i++) wrf(obj + 0xB4 + 4 * i, it->vel[i]);
            wrf(obj + 0xC0, v);
            logf("cutscene", "object %08X dies in the scene: flies on at %.0f", obj, v);
        }
    }
    // (a puppet's own Update, which flies the fall, doesn't run: let go. A BOOM's was already; one shot down on a MOVE not)
    if (worldspawn::isPuppet(obj)) worldspawn::requestPuppet(obj, false);
}
void keepPosed() {
    if (s_posed.empty() || s_run.phase != Phase::Scene) return;
    for (const Posed& h : s_posed) {
        if (!guestPtr(h.obj) || pk32(h.obj + 0x80) != h.vt || (pk32(h.obj) & 2u) || dead(h.obj) || control::find(h.obj)) continue;
        const Pose now = poseNow(h.obj);
        double d = 0, q = 0;
        for (int i = 0; i < 3; i++) d += (double(now.pos[i]) - h.p.pos[i]) * (double(now.pos[i]) - h.p.pos[i]);
        for (int i = 0; i < 4; i++) q += double(now.q[i]) * h.p.q[i];
        if (d > 1e-6 || std::fabs(q) < 0.9999999) putAt(h.obj, h.p);
    }
}
void friendlyHit(u32 obj) {
    if (s_missionT < 0 || !obj || s_ffHits.size() >= 256) return;  // (only while the mission clock runs)
    if (std::none_of(s_cues.begin(), s_cues.end(), [](const Cue& q) { return q.ff; })) return;
    if (std::find(s_ffHits.begin(), s_ffHits.end(), obj) == s_ffHits.end()) s_ffHits.push_back(obj);  // (one a frame each)
}

// THE MISSION GRAPH's clock and events (above s_mission): once a frame while a custom level is played. Its events in
// (from, to] go off: TEXT shows over its bar (publishTexts, while no cutscene plays), VOICE / SOUND / MUSIC play,
// SPAWN makes its unit (it stays), BOOM / REMOVE / SHOW / HIDE / WAKE / FREEZE work on their object, PLAY CUTSCENE
// starts that cutscene (the clock waits for it), WIN / LOSE end the mission (in the level editor the play test stops
// instead: the editor would close)
// The editor's PLAY has no craft and nothing to end: PLAY CUTSCENE, WIN and LOSE are only told
bool previewOnly(const sg::Event& e) {
    if (!s_preview) return false;
    if (e.kind == sg::Kind::PlayCut) {
        emit("mission_preview", std::string("cutscene"), double(e.shot));
    } else if (e.kind == sg::Kind::Win || e.kind == sg::Kind::Lose) {
        gfx::toast(lang::text(e.kind == sg::Kind::Win ? "CUTSCENE_TOAST_GRAPH_WIN" : "CUTSCENE_TOAST_GRAPH_LOSE"));
    } else {
        if (e.kind == sg::Kind::Music) s_previewSong = true;
        return false;
    }
    logf("cutscene", "mission graph %.1f s: %s only told (PLAY)", e.t, sg::kindName(e.kind));
    return true;
}
void missionEvents(const Scene& sc, double from, double to) {
    if (s_missionEnded) return;  // (2026-12-18: one end: after a WIN / LOSE nothing more goes off, e.g. no LOSE after a WIN)
    for (const sg::Event* ep : byTime(sc)) {
        const sg::Event& e = *ep;
        if (!(from < e.t && e.t <= to) || previewOnly(e)) continue;
        switch (e.kind) {
        case sg::Kind::Voice:
        case sg::Kind::Sound:
        case sg::Kind::Music: hear(e); break;
        case sg::Kind::Spawn: spawnUnit(e); break;
        case sg::Kind::Boom:
        case sg::Kind::Remove:
        case sg::Kind::Show:
        case sg::Kind::Hide:
        case sg::Kind::Wake:
        case sg::Kind::Freeze:
            applyMark(e);
            if (e.kind == sg::Kind::Remove)  // (taken away, not destroyed: its ON DAMAGE timelines don't go off)
                for (Cue& q : s_cues)
                    if (q.id == e.id && q.start < 0) q.start = std::numeric_limits<double>::infinity();
            break;
        case sg::Kind::PlayCut:
            if (const Cut* k = cutOf(e.shot); k && !k->scenes.empty()) {
                for (const Step& st : stepsOf(*k)) s_request.push_back(st);
                logf("cutscene", "mission graph %.1f s: cutscene %d", e.t, e.shot);
            } else {
                logf("cutscene", "mission graph %.1f s: no cutscene %d (or no scenes in it)", e.t, e.shot);
            }
            break;
        case sg::Kind::Action: runAction(e); break;
        case sg::Kind::Wave:  // (wave.lua makes its flight groups)
            logf("cutscene", "mission graph %.1f s: send wave %s", e.t, e.text.c_str());
            if (!e.text.empty()) emit("send_wave", e.text);
            break;
        case sg::Kind::Call:  // (placed objects HIDDEN FOR CUTSCENE by that name: world_spawn.cpp)
            logf("cutscene", "mission graph %.1f s: CALL %s", e.t, e.text.c_str());
            if (!e.text.empty()) worldspawn::callWaiting(e.text), emit("mission_call", e.text);
            break;
        case sg::Kind::Objective:  // (the pause screen's: custom_level.cpp hle_PauseObjectivesLoad)
            if (const std::string why = level::setObjective(e.shot, e.text.empty() ? nullptr : &e.text, e.how); !why.empty())
                logf("cutscene", "mission graph %.1f s: %s", e.t, why.c_str());
            break;
        case sg::Kind::Win:
        case sg::Kind::Lose: {
            const bool won = e.kind == sg::Kind::Win;
            s_missionEnded = true;
            if (playmode::startedInEdit()) {  // (the editor's play test: it stops, the editor stays)
                gfx::toast(lang::text(won ? "CUTSCENE_TOAST_GRAPH_WIN" : "CUTSCENE_TOAST_GRAPH_LOSE"));
                playmode::requestStop();
                logf("cutscene", "mission graph %.1f s: %s (the editor's play test stops)", e.t, won ? "win" : "lose");
            } else if (const std::string why = level::finish(won); !why.empty()) {
                logf("cutscene", "mission graph %.1f s: %s: %s", e.t, won ? "win" : "lose", why.c_str());
            } else {
                logf("cutscene", "mission graph %.1f s: %s", e.t, won ? "win" : "lose");
            }
            return;  // (nothing after the end)
        }
        default: break;  // (TEXT: publishTexts)
        }
    }
}
// ON DAMAGE: a watched object's health now (a flight group: its fighters' together), -1 when it is gone
int64_t cueHealth(u32 id) {
    u32 group = 0;
    const std::vector<u32> objs = worldspawn::objectsOfId(id, &group);
    const bool flock = group && worldspawn::spawnedClass(group) == 0x87;
    int64_t hp = 0;
    bool any = false;
    for (const u32 o : objs) {
        if (flock && o == group) continue;  // (the invisible leader: its fighters are what is hit)
        if (!guestPtr(o) || (pk32(o) & 2u)) continue;
        // (a fallen AT-AT is down, as the original missions count it: it keeps 200 health until its head is shot)
        if (!::rt::atat::fallen(o)) hp += std::max<int64_t>(0, int64_t(int32_t(pk32(o + 0xE4))));
        any = true;
    }
    return any ? hp : -1;
}
// each frame of the mission clock (also while a cutscene plays: what it hits counts): the ON DAMAGE timelines that go
// off now, then their events in (from, to] on the mission clock
void cuesFrame(double from, double to) {
    // (by place, its events on a copy: a WIN / LOSE among them may end the level and empty s_cues)
    for (size_t i = 0; i < s_cues.size(); i++) {
        Cue& q = s_cues[i];
        if (q.first || !inSequence(q)) continue;  // (SEQ n START: startSequence)
        if (q.ff) {  // ON FRIENDLY FIRE: a hit this frame on its object (or any), and not too soon after the last time
            if (s_ffHits.empty()) continue;
            if (q.start >= 0 && (q.again <= 0 || !std::isfinite(q.start) || to < q.start + q.again)) continue;
            const std::vector<u32> objs = q.id ? worldspawn::objectsOfId(q.id) : std::vector<u32>{};
            const bool hit = !q.id || std::any_of(s_ffHits.begin(), s_ffHits.end(),
                                                  [&](u32 o) { return std::find(objs.begin(), objs.end(), o) != objs.end(); });
            if (!hit) continue;
            q.start = to;
            logf("cutscene", "mission graph %.1f s: ON FRIENDLY FIRE on %s: its timeline starts", to, q.id ? objectLabel(q.id).c_str() : "any friendly");
            const Scene sc = q.scene;
            missionEvents(sc, -1.0, 0.0);
            continue;
        }
        if (q.start >= 0) continue;
        if (q.objs) {  // (not between two sequences: the goals listed are the one's that ended)
            if (s_seqNew) continue;
            // ON ALL OBJECTIVES DONE: every objective shown (words, not hidden) is done, at least one
            int shown = 0, done = 0;
            for (int n = 1; n <= level::kObjectives; n++) {
                const level::Objective o = level::objective(n);
                if (o.text.empty() || o.state == level::kObjHidden) continue;
                shown++;
                if (o.state == level::kObjDone) done++;
            }
            if (!shown || done < shown) continue;
            q.start = to;
            logf("cutscene", "mission graph %.1f s: ON ALL OBJECTIVES DONE (%d of %d): its timeline starts", to, done, shown);
            const Scene sc = q.scene;
            missionEvents(sc, -1.0, 0.0);
            continue;
        }
        if (q.allOf) {  // ON ALL DESTROYED: each of its objects seen alive once, and now gone or dead
            if (q.all.empty()) continue;
            q.seen.resize(q.all.size(), 0);
            int left = 0;
            for (size_t k = 0; k < q.all.size(); k++) {
                const int64_t hp = cueHealth(q.all[k]);
                if (hp <= 0 && worldspawn::putAway(q.all[k])) q.seen[k] = 0;  // (another sequence's, or on its way: not destroyed)
                if (hp > 0 && !q.seen[k]) {
                    q.seen[k] = 1;
                    logf("cutscene", "mission graph %.1f s: ON ALL DESTROYED: watching %s", to, objectLabel(q.all[k]).c_str());
                }
                if (hp > 0 || !q.seen[k]) left++;  // (not seen yet, e.g. hidden until called: it still counts)
            }
            if (left) continue;
            q.start = to;
            logf("cutscene", "mission graph %.1f s: ON ALL DESTROYED (%zu object(s)): its timeline starts", to, q.all.size());
            const Scene sc = q.scene;
            missionEvents(sc, -1.0, 0.0);
            continue;
        }
        if (q.lost) {  // ON OBJECTIVE LOST: objectives.lua said so many of that card's ships are gone
            if (std::none_of(s_lost.begin(), s_lost.end(), [&](const auto& l) { return l.first == q.card && l.second >= q.lost; })) continue;
            q.start = to;
            logf("cutscene", "mission graph %.1f s: ON OBJECTIVE LOST, card %d, %d lost: its timeline starts", to, q.card, q.lost);
            const Scene sc = q.scene;
            missionEvents(sc, -1.0, 0.0);
            continue;
        }
        if (q.wave) {  // ON WAVE DESTROYED: attack.lua said that wave is down (ON CHALLENGE WAVE: challenge.lua)
            if (std::find(s_wavesDown.begin(), s_wavesDown.end(), q.wave + q.cw * 100) == s_wavesDown.end()) continue;
            q.start = to;
            logf("cutscene", "mission graph %.1f s: ON %s WAVE %d %s: its timeline starts", to, q.cw ? "CHALLENGE" : "", q.wave,
                 q.cw == 1 ? "START" : q.cw == 2 ? "END" : "DESTROYED");
            const Scene sc = q.scene;
            missionEvents(sc, -1.0, 0.0);
            continue;
        }
        const int64_t hp = cueHealth(q.id);
        if (hp <= 0 && worldspawn::putAway(q.id)) {  // (another sequence's, or being made again: not destroyed)
            q.full = 0;
            continue;
        }
        if (hp > 0 && q.full == 0) {  // (100 %: what it has when the mission clock first sees it)
            q.full = hp, q.tenth = 10;
            logf("cutscene", "mission graph %.1f s: ON %s of #%u: watching, health %lld", to, q.pct > 0 ? "DAMAGE" : "DEATH", q.id,
                 (long long)hp);
        }
        if (q.full <= 0) continue;  // (never seen: nothing to drop from)
        if (const int tenth = int(std::clamp<int64_t>(std::max<int64_t>(hp, 0) * 10 / q.full, 0, 10)); tenth < q.tenth) {
            q.tenth = tenth;  // (so a test shows whether it is hit at all)
            logf("cutscene", "mission graph %.1f s: #%u is down to %lld of %lld health (ON %s at %d %%)", to, q.id,
                 (long long)std::max<int64_t>(hp, 0), (long long)q.full, q.pct > 0 ? "DAMAGE" : "DEATH", q.pct);
        }
        const bool fire = q.pct > 0 ? (hp <= 0 || hp * 100 <= int64_t(q.pct) * q.full) : hp <= 0;
        if (!fire) continue;
        q.start = to;
        logf("cutscene", "mission graph %.1f s: ON DAMAGE of #%u at %d %% (health %lld of %lld): its timeline starts", to, q.id,
             q.pct, (long long)std::max<int64_t>(hp, 0), (long long)q.full);
        const Scene sc = q.scene;
        missionEvents(sc, -1.0, 0.0);
    }
    for (size_t i = 0; i < s_cues.size(); i++) {
        const Cue& q = s_cues[i];
        if (!(inSequence(q) && q.start >= 0 && std::isfinite(q.start) && to > from && to > q.start)) continue;
        const double a = std::max(from, q.start) - q.start, b = to - q.start;
        if (std::none_of(q.scene.events.begin(), q.scene.events.end(), [&](const sg::Event& e) { return a < e.t && e.t <= b; })) continue;
        const Scene sc = q.scene;
        missionEvents(sc, a, b);
    }
    s_ffHits.clear();
}
// MISSION START's events: only while sequence 1 runs (a mission with no sequences always does), or in every one
bool missionRuns() { return s_seq == 1 || s_missionAll; }
// the player has control in the running sequence: its SEQ n START timeline starts
void startSequence() {
    s_seqNew = false;
    for (size_t i = 0; i < s_cues.size(); i++) {
        Cue& q = s_cues[i];
        if (!q.first || q.seq != s_seq || q.start >= 0) continue;
        q.start = s_missionT;
        logf("cutscene", "mission graph %.1f s: SEQ %d START: its timeline starts (%zu event(s))", s_missionT, s_seq, q.scene.events.size());
        const Scene sc = q.scene;  // (a WIN / LOSE among them may end the level and empty s_cues)
        missionEvents(sc, -1.0, 0.0);
        return;
    }
}
// the TEXTs shown now: MISSION START's and those of the ON DAMAGE timelines that went off (on their clocks)
void missionTexts() {
    Scene all;
    if (missionRuns())
        for (const sg::Event& e : s_mission.events)
            if (e.kind == sg::Kind::Text) all.events.push_back(e);
    for (const Cue& q : s_cues)
        if (inSequence(q) && q.start >= 0 && std::isfinite(q.start))
            for (sg::Event e : q.scene.events)
                if (e.kind == sg::Kind::Text) e.t += q.start, all.events.push_back(std::move(e));
    publishTexts(&all, s_missionT);
}
void missionFrame(bool playingNow) {
    if (!playingNow) {
        if (s_missionT >= 0) {
            logf("cutscene", "mission graph: the play stopped at %.1f s", s_missionT);
            if (s_run.phase == Phase::Off) publishTexts(nullptr, 0.0);
            level::clearObjectives();  // (a play test's: the next one starts with none)
            s_frozenIds.clear();       // (the mission graph's FREEZEs end with the play)
        }
        s_missionT = -1;
        s_missionEnded = false;
        s_seqNew = false;
        for (Cue& q : s_cues) q.start = -1, q.full = 0, q.tenth = 10, q.seen.clear();
        s_ffHits.clear(), s_wavesDown.clear(), s_lost.clear();
        return;
    }
    if (s_mission.events.empty() && s_cues.empty() && s_missionT < 0 && !s_preview) return;
    const bool cutscene = s_run.phase != Phase::Off || !s_request.empty();
    if (s_missionT < 0) {  // (0 s: the player has control: no cutscene, no fly-in to come, the craft flying)
        if (s_preview) {  // (PLAY: once the placed objects' stand-ins are made)
            if (cutscene || worldspawn::spawnsPending()) return;
        } else {
            const u32 craft = pk32(gaddr::kPlayer);
            if (cutscene || playmode::flyInWanted() || !guestPtr(craft) || pk32(craft + 0x370) == 8) return;
        }
        s_missionT = 0;
        s_missionEnded = false;
        for (Cue& q : s_cues) q.start = -1, q.full = 0, q.seen.clear();
        logf("cutscene", "mission graph: %s: its clock starts (%zu event(s), %zu ON DAMAGE)",
             s_preview ? "PLAY" : "the player has control", s_mission.events.size(), s_cues.size());
        if (s_preview) emit("mission_preview", std::string("start"), 0.0);
        if (missionRuns()) missionEvents(s_mission, -1.0, 0.0);
        startSequence();
        cuesFrame(0.0, 0.0);
    } else if (!cutscene && rd32(gaddr::kGameState) != 2) {
        const double was = s_missionT;
        s_missionT += std::clamp(s_clockStep, 0.0, kMaxStep);
        if (missionRuns()) missionEvents(s_mission, was, s_missionT);
        cuesFrame(was, s_missionT);
        if (s_seqNew) s_wavesDown.clear(), startSequence();  // (its ATTACK waves count anew)
    } else {
        cuesFrame(s_missionT, s_missionT);  // (a cutscene or a pause: hits still count; their clocks wait)
    }
    // (2026-12-18: FREEZE on a path-riding AT-AT "nothing happening": its path woke it the next frame) a
    // mission graph FREEZE holds until a WAKE, BOOM or REMOVE, as a cutscene's does (a playing scene keeps its own)
    if (s_run.phase == Phase::Off && s_missionT >= 0) keepFrozen();
    if (s_run.phase == Phase::Off && s_request.empty() && s_missionT >= 0) missionTexts();
}

// PLAY's PAUSE: the world gets next to no time, but fighters in formation still creep (2.4 units a second, measured:
// their flock moves them a little every frame): put back where they stood, before this frame's updates
bool previewPaused() { return s_preview && worldspawn::scenePlaying() && cam::worldPaused(); }
struct Still {
    u32 obj, vt;
    Pose p;
};
std::vector<Still> s_still;
bool s_stillOn = false, s_stillMusic = false;
void pauseFrame(Ctx& c) {
    const bool on = previewPaused();
    if (on != s_stillOn) {
        s_stillOn = on;
        s_still.clear();
        if (on) {
            for (const auto& [obj, cls] : worldspawn::spawnedObjects())
                if (cls == 0x87)
                    for (const u32 m : worldspawn::flockMembers(obj))
                        if (guestPtr(m) && !dead(m)) s_still.push_back({m, pk32(m + 0x80), poseNow(m)});
            s_stillMusic = !musicPaused(c);
            if (s_stillMusic) musicPause(c, true, "PLAY is paused");
        } else if (s_stillMusic) {
            musicPause(c, false, "PLAY goes on");
        }
        logf("cutscene", "PLAY %s at %.1f s (%zu fighter(s) in formation)", on ? "paused" : "goes on", s_missionT, s_still.size());
    }
    for (const Still& k : s_still)
        if (guestPtr(k.obj) && pk32(k.obj + 0x80) == k.vt && !dead(k.obj)) putAt(k.obj, k.p);
}
// PLAY's graph is over (STOP, a test flight, the level's end)
void previewEnd(Ctx& c) {
    s_preview = false;
    cam::setWorldPaused(false);
    pauseFrame(c);
    if (s_previewSong) musicPause(c, true, "PLAY stopped");  // (the next song resumes it: lua_menu.cpp missionFrame)
    s_previewSong = false;
    emit("mission_preview", std::string("stop"), 0.0);
}

void frame(Ctx& c, bool inMission) {
    noteFlown();
    s_posed.clear();  // (this frame's poses: placed again below while a scene plays)
    if (!inMission) {
        if (s_preview) previewEnd(c), s_missionT = -1;
        if (s_take.phase != TakePhase::Off) {  // (the level ended under a take)
            s_take = Take{};
            s_recOn = false, s_recHold = false, s_recCraft = 0, s_recShow = 0, s_freeze = false;
        }
        ext::cutsceneFrame(c, false);  // (tools let go of the level's cutscenes: ext.h)
        if (s_run.phase != Phase::Off) finish(true, "the mission ended");
        s_request.clear();
        s_stopRequest = false;
        s_musicResume = false;
        if (!s_loaded) s_cuts.clear(), s_edit = 0;  // (a mod's cutscenes in a game mission go with it)
        return;
    }
    if (s_musicResume) musicPause(c, false, "the cutscene ended");
    s_musicResume = false;
    // (a save state loaded: the game is at another moment than the scene clock; ended as it is, nothing moved)
    if (s_stateLoaded.exchange(false) && s_run.phase != Phase::Off) finish(false, "a save state was loaded");
    takeFrame(c);  // (REC FLIGHT: a take's start, countdown, samples and end)
    if (s_loaded && s_run.phase == Phase::Off) syncShots();
    targetHereFrame(c);
    ext::cutsceneFrame(c, true);  // (tools built on the cutscenes: ext.h)
    // 2026-12-07: as the game's levels play their intro scene before the player flies in (their script, op A1E),
    // a custom level played for real (REAL PLAY, a custom mission, a "play" level; not TEST FLIGHT, never edit mode)
    // plays its PLAY AT LEVEL START cutscenes first, in number order, the craft held; then the game's own fly-in
    // (play_mode.cpp flyIn). None: the fly-in at once.
    const bool playingNow = s_loaded && playmode::playing();
    if (playingNow && !s_wasPlaying && playmode::realPlay() && s_run.phase == Phase::Off && s_request.empty()) {
        // (a REAL PLAY of sequence 2 and up: that sequence's START CUTSCENE instead)
        for (const Cut& k : s_cuts)
            if (s_seq > 1 ? k.n == s_seqCut : k.entrance)
                for (const Step& st : stepsOf(k)) s_request.push_back(st);
        if (!s_request.empty()) {
            logf("cutscene", "the level plays: its entrance cutscene(s) first (%zu scene(s)), then the fly-in", s_request.size());
            playmode::wantFlyIn();
        }
    }
    if (!playingNow && s_wasPlaying && s_run.phase != Phase::Off) finish(true, "the play stopped");
    if (!playingNow && s_wasPlaying) s_skipAfter.clear();  // (STOP: the editor makes its layout again)
    s_wasPlaying = playingNow;
    if (s_preview && (!s_loaded || !worldspawn::scenePlaying())) {
        missionFrame(false);  // (its clock stops; a test flight started from PLAY begins its own next frame)
        previewEnd(c);
    } else {
        pauseFrame(c);
        missionFrame(s_preview || (playingNow && s_take.phase == TakePhase::Off));  // (a REC FLIGHT take's test flight: no mission graph)
    }
    if (s_run.phase == Phase::Off && s_request.empty() && playmode::flyInWanted()) playmode::flyIn(c);
    if (!s_request.empty()) {
        std::vector<Step> list;
        list.swap(s_request);
        if (s_run.phase == Phase::Off) begin(c, std::move(list));
    }
    if (!s_skipAfter.empty() && !playmode::inLevel()) s_skipAfter.clear();  // (the level ended first)
    if (!s_skipAfter.empty() && s_run.phase == Phase::Off && !worldspawn::spawnsPending() &&
        !(s_skipReal && worldspawn::placedWaiting()))
        skipSettle(c);
    if (s_run.phase == Phase::Off) return;
    if (s_stopRequest || s_skip.exchange(false)) {
        s_stopRequest = false;
        return finish(true, "skipped", &c);
    }
    s_craft = pk32(gaddr::kPlayer);
    const double dt = rd32(gaddr::kGameState) == 2 ? 0.0 : std::clamp(s_clockStep, 0.0, kMaxStep);
    const Step st = s_run.list[s_run.at];
    if (s_run.phase != Phase::Scene) publishTexts(nullptr, 0.0);
    switch (s_run.phase) {
    case Phase::Resetting:  // (the layout being made again: then the placed objects wake, and the scene shows)
        if (worldspawn::spawnsPending() || (s_realReset && worldspawn::placedWaiting())) return;
        // (a real play's are let go as at the level's start, once all are made; the editor's PLAY begins again)
        if (!s_realReset)
            if (const std::string why = worldspawn::sceneBegin(); !why.empty()) logf("cutscene", "START reset: %s", why.c_str());
        if (const Scene* s = sceneOf(st)) {
            applyMusic(c, *s);
            enterScene(c, st, withCarry(*s));
        } else {
            nextScene(c);
        }
        return;
    case Phase::Scene: {
        const Scene* sp = sceneOf(st);
        if (!sp) return nextScene(c);
        const Scene s = withCarry(*sp);  // (a copy: a handler may change the cutscenes; with the MOVEs carried on)
        const double was = s_run.t;
        s_run.t += dt;
        publishTexts(&s, std::min(s_run.t, s.length));
        placeActors(s, std::min(s_run.t, s.length), false);
        playEvents(c, s, std::min(was, s.length), std::min(s_run.t, s.length));
        keepFrozen();
        runTimers();
        if (s_run.phase != Phase::Scene) return;
        showCamera(st.cut, s, std::min(s_run.t, s.length));  // (after the objects moved: a CHASE sees them this frame)
        // the fades: in from black over fade_in, out to black over fade_out (both inside the length)
        const double t = s_run.t, in = std::min(s.fadeIn, s.length), out = std::min(s.fadeOut, s.length);
        double black = 0.0;
        if (in > 0 && t < in) black = 1.0 - t / in;
        if (out > 0 && t > s.length - out) black = std::max(black, std::min(1.0, (t - (s.length - out)) / out));
        s_black = taking() ? 0.0 : black;
        if (t < s.length) return;
        s_timers.erase(std::remove_if(s_timers.begin(), s_timers.end(),
                                      [&](const Timer& tm) { return tm.cut == st.cut && tm.scene == st.scene; }),
                       s_timers.end());
        emit("scene_end", st.cut, st.scene);
        if (s_run.phase != Phase::Scene) return;  // (a handler stopped the cutscene)
        carryOn(s);
        if (s.gap > 0 && s_run.at + 1 < s_run.list.size()) {
            s_run.phase = Phase::Gap;
            s_run.t = 0;
            s_run.scene = 0;
            s_black = 1.0;
            return;
        }
        return nextScene(c);
    }
    case Phase::Gap: {
        s_run.t += dt;
        const Scene* s = sceneOf(st);
        if (s && s_run.t < s->gap) return;
        return nextScene(c);
    }
    case Phase::Off: return;
    }
}

void filterPad(PADStatus& p1) {
    if (s_recOn.load() && p1.err == PAD_ERR_NONE) s_recPad = p1.button;  // (a REC FLIGHT take: its shots)
    if (!s_playing.load() || s_recOn.load()) {  // (a REC FLIGHT take: the controls fly the craft)
        s_padWas = p1.err == PAD_ERR_NONE ? p1.button : 0;
        return;
    }
    if (p1.err != PAD_ERR_NONE) return;
    const u16 down = p1.button, pressed = u16(down & ~s_padWas);
    s_padWas = down;
    if (pressed & (kButtonB | kButtonStart)) s_skip = true;
    // the game sees idle controllers meanwhile (no pause menu, nothing for the held craft)
    p1.button = 0;
    p1.stickX = p1.stickY = p1.substickX = p1.substickY = 0;
    p1.triggerLeft = p1.triggerRight = 0;
}

// the TEXT overlays: the subtitles mod's look (lua_hud.cpp: 640 x 448 HUD units, 10 a size, a dark box, a shadow),
// centred, inside the letterbox (bottom / middle / top), wrapped at 80% of the width and at each line break, the
// speaker's name first in its colour; several at one place stack
void drawTexts(ImDrawList* dl, float w, float h, float bar) {
    std::vector<TextShown> texts;
    {
        std::lock_guard lk(s_textMu);
        texts = s_texts;
    }
    if (texts.empty()) return;
    ImFont* font = ImGui::GetFont();
    const float k = h / 448.f, edge = 20.f * k;
    float stack[3] = {0.f, 0.f, 0.f};
    for (const TextShown& x : texts) {
        if (x.alpha <= 0.01f) continue;
        const float fs = 10.f * k * x.size, pad = 4.f * k * x.size, rowGap = 2.f * k * x.size, maxW = w * 0.8f;
        const auto width = [&](const std::string& t) { return font->CalcTextSizeA(fs, 1e9f, 0.f, t.c_str()).x; };
        const auto rgba = [&](u32 c, float a) { return IM_COL32((c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, int(255.f * a)); };
        struct Piece {
            std::string t;
            ImU32 col;
        };
        std::vector<std::vector<Piece>> rows(1);
        float rowW = 0.f;
        if (!x.speaker.empty()) rows[0].push_back({x.speaker + ":", rgba(x.speakerColour, x.alpha)}), rowW = width(x.speaker + ": ");
        const ImU32 col = rgba(x.colour, x.alpha);
        std::istringstream lines(x.text);
        std::string line;
        bool first = true;
        while (std::getline(lines, line)) {
            if (!first) rows.emplace_back(), rowW = 0.f;
            first = false;
            std::istringstream words(line);
            std::string word, cur;
            while (words >> word) {
                const std::string next = cur.empty() ? word : cur + " " + word;
                if (rowW + width(next) > maxW && !cur.empty()) {
                    rows.back().push_back({cur, col});
                    rows.emplace_back(), rowW = 0.f;
                    cur = word;
                } else {
                    cur = next;
                }
            }
            if (!cur.empty()) rows.back().push_back({cur, col}), rowW += width(cur);
        }
        float boxW = 0.f;
        std::vector<float> rw;
        for (const auto& r : rows) {
            float v = 0.f;
            for (size_t i = 0; i < r.size(); i++) v += width(r[i].t) + (i ? width(" ") : 0.f);
            rw.push_back(v);
            boxW = std::max(boxW, v);
        }
        boxW += pad * 2.f;
        const float boxH = float(rows.size()) * fs + float(rows.size() - 1) * rowGap + pad * 2.f;
        const int place = std::clamp(x.place, 0, 2);
        float y = place == 0 ? h - bar - edge - boxH - stack[0] : place == 2 ? bar + edge + stack[2] : (h - boxH) * 0.5f + stack[1];
        stack[place] += boxH + 4.f * k;
        const float bx = (w - boxW) * 0.5f;
        dl->AddRectFilled(ImVec2(bx, y), ImVec2(bx + boxW, y + boxH), IM_COL32(0, 0, 0, int(110.f * x.alpha)), 2.f * k * x.size);
        const ImU32 shade = IM_COL32(0, 0, 0, int(170.f * x.alpha));
        float ry = y + pad;
        for (size_t r = 0; r < rows.size(); r++) {
            float rx = (w - rw[r]) * 0.5f;
            for (size_t i = 0; i < rows[r].size(); i++) {
                if (i) rx += width(" ");
                const Piece& q = rows[r][i];
                dl->AddText(font, fs, ImVec2(rx + 1.f, ry + 1.f), shade, q.t.c_str());
                dl->AddText(font, fs, ImVec2(rx, ry), q.col, q.t.c_str());
                rx += width(q.t);
            }
            ry += fs + rowGap;
        }
    }
}
// the letterbox bars (k: how far they are in, 0 .. 1) and the TEXT overlays at w x h
void barsAndTexts(ImDrawList* dl, float w, float h, float k) {
    const float bar = k > 0.f ? std::max(0.f, (h - w / float(kBarAspect)) * 0.5f * k) : 0.f;
    if (bar > 0.f) {
        dl->AddRectFilled(ImVec2(0, 0), ImVec2(w, bar), IM_COL32(0, 0, 0, 255));
        dl->AddRectFilled(ImVec2(0, h - bar), ImVec2(w, h), IM_COL32(0, 0, 0, 255));
    }
    drawTexts(dl, w, h, bar);
}
void drawBars(ImDrawList* dl, float w, float h) {
    static float k = 0.f;
    const float want = s_bars.load() ? 1.f : 0.f;
    const float step = std::max(ImGui::GetIO().DeltaTime, 0.f) / float(kBarSlide);
    k = want > k ? std::min(want, k + step) : std::max(want, k - step);
    // a tool (ext::overlayWanted: a video render) gets the same bars and texts at its size, for its frames (they are
    // ImGui's, not in the game's picture)
    if (float rw = 0, rh = 0; ext::overlayWanted(rw, rh)) {
        ImDrawList ov(ImGui::GetDrawListSharedData());
        ov._ResetForNewFrame();
        ov.PushTextureID(ImGui::GetIO().Fonts->TexID);
        ov.PushClipRect(ImVec2(0, 0), ImVec2(rw, rh));
        barsAndTexts(&ov, rw, rh, k);
        ext::overlayDrawn(ov, rw, rh);
    }
    if (w <= 0.f || h <= 0.f) return;
    barsAndTexts(dl, w, h, k);
    drawTake(dl, w, h);
}

// the SOUND BROWSER's lists for ui.pick (lua_play.cpp, guest thread): the voice lines, the named sounds, the songs
void soundLists(std::shared_ptr<const std::vector<scenegraph::Line>>& voices, std::shared_ptr<const std::vector<scenegraph::Line>>& sounds,
                std::shared_ptr<const std::vector<scenegraph::Line>>& songs) {
    detail::loadLines();
    voices = detail::s_voiceList, sounds = detail::s_soundList, songs = detail::songList();
}
bool soundName(int id, std::string& name, std::string& category) {
    detail::loadLines();
    for (const sg::Line& l : *detail::s_soundList)
        if (l.id == id) {
            name = l.text, category = l.who;
            return true;
        }
    return false;
}
void setSoundName(int id, const std::string& name, const std::string& category) {
    detail::loadLines();
    if (name.empty()) detail::s_soundNamed.erase(id);
    else detail::s_soundNamed[id] = {category, name};
    detail::s_soundList = detail::soundsWithNames();  // (a new list: open browsers see it the next time they open)
}
void clearSoundNames() {
    if (detail::s_soundNamed.empty()) return;
    detail::s_soundNamed.clear();
    if (detail::s_soundList) detail::s_soundList = detail::soundsWithNames();
}
}  // namespace rt::cutscene

// ---- Lua --------------------------------------------------------------------------------------------------------------
// A cutscene (n | "name"): { n, name, entrance, scenes = { scene, ... } }; a scene (s: its place, from 1):
//   { s, length, fade_in, fade_out, gap, music = "keep" | "none" | <music name>, letterbox, world = "run" | "freeze",
//     start = "continue" | "reset", camera = {x, y, z, yaw, pitch, roll, fov} }
// Playing (each next frame; true, or false and why):
//   cutscene.play(n)            every scene of cutscene n, in order       cutscene.play_scene(n, s)  one scene of it
//   cutscene.stop()             true if one was playing (as a skip)       cutscene.playing()         true while one plays
//   cutscene.current()          n, s showing now (nil in a gap / none)    cutscene.time()            seconds into scene s
//   cutscene.at(seconds, fn)    fn(time) once, when the scene showing now reaches that time on its clock (game time)
//   cutscene.entrance()         the numbers of the cutscenes that play at level start, in order
// Editing (the editor's cutscene mode; the edited cutscene's scenes are the free camera's shots):
//   cutscene.list() / cutscene.get(n)                 cutscene.new([{name, entrance}]) -> n, or nil and why
//   cutscene.set(n, {name, entrance})                 cutscene.remove(n) (the others keep their numbers)
//   cutscene.edit([n]) -> the edited cutscene's n    cutscene.add_scene(n [, settings]) -> s (at the end)
//   cutscene.set_scene(n, s, settings)                cutscene.remove_scene(n, s) (the later scenes move up one)
//   cutscene.trim(n [, s]) -> { {s, length}, ... }    scenes more than 5 s longer than their content cut to it + 5 s
// Puppets (a scene's puppets hold their start pose, or follow their recorded track (the old RECORD's), while it plays):
//   cutscene.puppet(n, s, object [, on])   object (handle / address) one of scene s's puppets (its start: where it is
//                                          now) or, on = false, not
//   cutscene.puppets(n, s)                 { {id, object (nil: not there now), moves}, ... }
// The scene graph (scene_graph.h: a scene's events on its clock; i: an event's place in its scene's list, from 1):
//   cutscene.events(n, s) -> { {i, t, type, id, object, path, speed, dur, at, at_object, how, rate}, ... }
//   cutscene.add_event(n, s, {t, type, object | id, path, speed, dur, at, rate, how}) -> i, or nil and why
//       type "move" (path, speed (0: its own), dur (none: the path's time)), "fire" (dur, rate, at: an object or none
//       = straight ahead), "boom" (how "explode" | "crash"), "wake", "freeze", "show", "hide", "freeze_hide",
//       "hyperspace" (dur: it arrives where it stands at the scene's start by the bar's end; not there before),
//       "remove" (a real mission: gone for good; the editor: hidden until the cutscene ends), "spin" (dur, flip, roll,
//       turn degrees, all at once: turns about its own axes over the bar, on top of its MOVE; stays turned; the old
//       degrees + how "flip" | "roll" | "turn" still read), "voice" (line: a voice line's id 1 - 3947, queued as
//       voice.play), "sound" (line: a sound 0 - 521, volume 0 - 127, as sfx.play); both on the TEXT row, no object
//   cutscene.set_event(n, s, i, {t, path, speed, dur, at, rate, how}) / cutscene.remove_event(n, s, i)
// Events: "cutscene_start" (n), "scene_start" (n, s), "scene_end" (n, s), "cutscene_end" (n, skipped)
namespace rt::lua::cutscene {
namespace cs = rt::cutscene;
namespace {

using Result = std::tuple<bool, std::string>;

bool inMission() { return rt::guestPtr(pk32(gaddr::kPlayer)) || rt::playmode::inLevel(); }
bool playingNow() { return cs::s_run.phase != cs::Phase::Off || !cs::s_request.empty(); }

sol::table sceneTable(sol::state_view lua, const cs::Scene& s, int place) {
    sol::table t = lua.create_table();
    t["s"] = place;
    t["length"] = s.length;
    t["fade_in"] = s.fadeIn;
    t["fade_out"] = s.fadeOut;
    t["gap"] = s.gap;
    t["music"] = s.music;
    t["letterbox"] = s.letterbox;
    t["world"] = s.freeze ? "freeze" : "run";
    t["start"] = s.reset ? "reset" : "continue";
    t["handheld"] = s.handheld;
    sol::table pilots = lua.create_table();  // (placed ids; a flight group by its name)
    for (const u32 id : s.pilots) {
        if (rt::scenegraph::groupRow(id)) pilots.add(cs::groupName(id));
        else pilots.add(id);
    }
    t["pilots"] = pilots;
    sol::table c = lua.create_table();
    c["x"] = s.cam.x, c["y"] = s.cam.y, c["z"] = s.cam.z;
    c["yaw"] = s.cam.yaw, c["pitch"] = s.cam.pitch, c["roll"] = s.cam.roll, c["fov"] = s.cam.fov;
    t["camera"] = c;
    t["puppets"] = int(s.actors.size());
    t["camera_moves"] = !s.camTrack.empty();
    if (s.target.on) {
        sol::table g = lua.create_table();
        g["x"] = s.target.pos[0], g["y"] = s.target.pos[1], g["z"] = s.target.pos[2];
        g["path"] = s.target.path;
        g["speed"] = s.target.speed;
        g["follow"] = s.target.follow;
        if (const u32 obj = s.target.follow ? rt::worldspawn::objectOfId(s.target.follow) : 0) g["follow_object"] = double(obj);
        t["target"] = g;
    }
    return t;
}
sol::table cutTable(sol::state_view lua, const cs::Cut& k) {
    sol::table t = lua.create_table();
    t["n"] = k.n;
    t["name"] = k.name;
    t["entrance"] = k.entrance;
    sol::table scenes = lua.create_table();
    for (size_t i = 0; i < k.scenes.size(); i++) scenes[i + 1] = sceneTable(lua, k.scenes[i], int(i + 1));
    t["scenes"] = scenes;
    return t;
}

}  // namespace

// a cutscene by its number or its name (any case), nullptr none
cs::Cut* cutOf(const sol::object& o) {
    if (o.get_type() == sol::type::number) {
        const double d = o.as<double>();
        return std::isfinite(d) ? cs::cutOf(int(d)) : nullptr;
    }
    if (o.is<std::string>()) {
        const std::string want = cs::lower(o.as<std::string>());
        for (cs::Cut& k : cs::s_cuts)
            if (!k.name.empty() && cs::lower(k.name) == want) return &k;
    }
    return nullptr;
}
// scene s (from 1) of k, else 0
int placeOf(const cs::Cut& k, double s) {
    return std::isfinite(s) && s >= 1 && s <= double(k.scenes.size()) ? int(s) : 0;
}

namespace {

bool given(const sol::table& t, const char* key) {
    const sol::object v = t[key];
    return v.valid() && v.get_type() != sol::type::lua_nil;
}

// a cutscene's settings from Lua: "" or why (nothing changes then)
std::string applyCut(cs::Cut& k, const sol::table& t) {
    std::string name = k.name;
    bool entrance = k.entrance;
    if (given(t, "name")) {
        const sol::object v = t["name"];
        if (!v.is<std::string>()) return "name is a string";
        name = v.as<std::string>();
        for (char& ch : name)
            if (u8(ch) < 0x20) ch = ' ';
        if (name.size() > cs::kMaxName) return "the name is longer than 32 letters";
        if (!name.empty() && std::all_of(name.begin(), name.end(), [](char ch) { return ch >= '0' && ch <= '9'; }))
            return "a name can't be only digits (it would read as a cutscene number)";
    }
    if (given(t, "entrance")) {
        const sol::object v = t["entrance"];
        if (v.get_type() != sol::type::boolean) return "entrance is true or false";
        entrance = v.as<bool>();
    }
    k.name = name;
    k.entrance = entrance;
    return "";
}

// a scene's settings from Lua: "" or why (nothing changes then)
std::string applyScene(cs::Scene& s, const sol::table& t) {
    cs::Scene n = s;
    const auto number = [&](const char* key, double& out, double lo, double hi) -> std::string {
        if (!given(t, key)) return "";
        const sol::object v = t[key];
        if (v.get_type() != sol::type::number || !std::isfinite(v.as<double>())) return std::string(key) + " is a number";
        out = std::clamp(v.as<double>(), lo, hi);
        return "";
    };
    const auto text = [&](const char* key, std::string& out) -> std::string {
        if (!given(t, key)) return "";
        const sol::object v = t[key];
        if (!v.is<std::string>()) return std::string(key) + " is a string";
        out = v.as<std::string>();
        return "";
    };
    std::string why, music = n.music, world = n.freeze ? "freeze" : "run", start = n.reset ? "reset" : "continue";
    if (!(why = number("length", n.length, cs::kMinLength, cs::kMaxLength)).empty()) return why;
    if (!(why = number("fade_in", n.fadeIn, 0.0, cs::kMaxFade)).empty()) return why;
    if (!(why = number("fade_out", n.fadeOut, 0.0, cs::kMaxFade)).empty()) return why;
    if (!(why = number("gap", n.gap, 0.0, cs::kMaxGap)).empty()) return why;
    if (!(why = number("handheld", n.handheld, 0.0, 3.0)).empty()) return why;
    if (given(t, "pilots")) {  // the whole list: placed ids and flight group names ({} = none)
        const sol::object v = t["pilots"];
        if (v.get_type() != sol::type::table) return "pilots is a list of placed ids and flight group names";
        std::vector<u32> ids;
        for (const auto& [k, e] : v.as<sol::table>()) {
            u32 id = 0;
            if (e.get_type() == sol::type::number) id = u32(e.as<double>());
            else if (e.is<std::string>()) id = cs::groupId(e.as<std::string>());
            if (!id) return "pilots is a list of placed ids and flight group names";
            if (std::find(ids.begin(), ids.end(), id) == ids.end()) ids.push_back(id);
        }
        n.pilots = std::move(ids);
    }
    if (!(why = text("music", music)).empty()) return why;
    if (music != "keep" && music != "none" && !cs::songNamed(music)) return "music is \"keep\", \"none\" or a music name (music.name(song))";
    n.music = music;
    if (given(t, "letterbox")) {
        const sol::object v = t["letterbox"];
        if (v.get_type() != sol::type::boolean) return "letterbox is true or false";
        n.letterbox = v.as<bool>();
    }
    if (!(why = text("world", world)).empty()) return why;
    if (world != "run" && world != "freeze") return "world is \"run\" or \"freeze\"";
    n.freeze = world == "freeze";
    if (!(why = text("start", start)).empty()) return why;
    if (start != "continue" && start != "reset") return "start is \"continue\" or \"reset\"";
    n.reset = start == "reset";
    if (given(t, "camera")) {
        const sol::object v = t["camera"];
        if (!v.is<sol::table>()) return "camera is a table {x, y, z, yaw, pitch, roll, fov}";
        const sol::table c = v.as<sol::table>();
        const auto field = [&](const char* key, double& out, double lo, double hi) -> bool {
            if (!given(c, key)) return true;
            const sol::object f = c[key];
            if (f.get_type() != sol::type::number || !std::isfinite(f.as<double>())) return false;
            out = std::clamp(f.as<double>(), lo, hi);
            return true;
        };
        if (!field("x", n.cam.x, -1e7, 1e7) || !field("y", n.cam.y, -1e7, 1e7) || !field("z", n.cam.z, -1e7, 1e7) ||
            !field("yaw", n.cam.yaw, -3600, 3600) || !field("pitch", n.cam.pitch, -90, 90) || !field("roll", n.cam.roll, -180, 180) ||
            !field("fov", n.cam.fov, 0, 170))
            return "camera's fields are numbers";
    }
    if (given(t, "target")) {
        const sol::object v = t["target"];
        cs::Target& g = n.target;
        const auto ahead = [&] {  // 300 ahead of the scene's camera
            const double yaw = n.cam.yaw * cs::kPi / 180.0, pitch = n.cam.pitch * cs::kPi / 180.0;
            g.pos[0] = n.cam.x + std::sin(yaw) * std::cos(pitch) * 300.0;
            g.pos[1] = n.cam.y + std::sin(pitch) * 300.0;
            g.pos[2] = n.cam.z + std::cos(yaw) * std::cos(pitch) * 300.0;
        };
        if (v.get_type() == sol::type::boolean) {
            if (v.as<bool>() && !g.on) ahead();
            g.on = v.as<bool>();
        } else if (v.is<std::string>() && v.as<std::string>() == "here") {
            // (cutscene.set_scene: frame puts it where the view looks)
        } else if (v.is<sol::table>()) {
            const sol::table o = v.as<sol::table>();
            const bool wasOn = g.on;
            g.on = !given(o, "on") || o["on"].get_type() != sol::type::boolean || o["on"].get<bool>();
            if (g.on && !wasOn) ahead();
            const char* keys[3] = {"x", "y", "z"};
            for (int k = 0; k < 3; k++)
                if (given(o, keys[k])) {
                    const sol::object f = o[keys[k]];
                    if (f.get_type() != sol::type::number || !std::isfinite(f.as<double>())) return "target's x, y, z are numbers";
                    g.pos[k] = std::clamp(f.as<double>(), -1e7, 1e7);
                }
            if (given(o, "path")) {
                const sol::object f = o["path"];
                if (!f.is<std::string>()) return "target's path is a path's name (\"\" none)";
                const std::string name = f.as<std::string>();
                if (!name.empty() && rt::splinepath::pathLength(name, nullptr) < 0) return "no path named \"" + name + "\"";
                g.path = name;
            }
            if (given(o, "speed")) {
                const sol::object f = o["speed"];
                if (f.get_type() != sol::type::number || !std::isfinite(f.as<double>())) return "target's speed is a number (0: fit the scene)";
                g.speed = std::clamp(f.as<double>(), 0.0, 100000.0);
            }
            if (given(o, "follow")) {
                const sol::object f = o["follow"];
                if (f.get_type() == sol::type::boolean && !f.as<bool>()) {
                    g.follow = 0;
                } else if (f.get_type() == sol::type::number) {
                    const double h = f.as<double>();
                    const u32 id = h == 0 ? 0 : rt::worldspawn::placedId(h);
                    if (h != 0 && !id) return "target's follow is a placed object (world.spawn), or false";
                    g.follow = id;
                } else {
                    return "target's follow is a placed object (world.spawn), or false";
                }
            }
        } else {
            return "target is true, false, \"here\" or a table {x, y, z, path, speed, follow}";
        }
    }
    s = std::move(n);
    return "";
}

Result queue(std::vector<cs::Step> list) {
    if (!inMission()) return {false, "not in a mission"};
    if (playingNow()) return {false, "a cutscene is playing (cutscene.stop first)"};
    if (list.empty()) return {false, "it has no scenes"};
    cs::s_request = std::move(list);
    return {true, ""};
}

// a graph event as Lua sees it
sol::table eventTable(sol::state_view lua, const rt::scenegraph::Event& e, size_t i) {
    namespace sg = rt::scenegraph;
    sol::table t = lua.create_table();
    t["i"] = int(i + 1);
    t["t"] = e.t;
    t["type"] = sg::kindName(e.kind);
    if (e.kind == sg::Kind::TargetMove) {
        t["dur"] = e.dur, t["ease"] = e.how == 0;
        if (e.at) {
            t["at"] = e.at;
            if (const u32 obj = rt::worldspawn::objectOfId(e.at)) t["at_object"] = double(obj);
        } else {
            t["path"] = e.path;
        }
        return t;
    }
    if (e.kind == sg::Kind::Text) {
        t["text"] = e.text, t["dur"] = e.dur, t["place"] = sg::howName(e.kind, e.how);
        t["colour"] = cs::hexOf(e.colour), t["size"] = e.size, t["fade"] = e.fade;
        if (!e.speaker.empty()) t["speaker"] = e.speaker, t["speaker_colour"] = cs::hexOf(e.speakerColour);
        return t;
    }
    if (e.kind == sg::Kind::Cut) {
        t["shot"] = e.shot;
        return t;
    }
    if (e.kind == sg::Kind::Music || e.kind == sg::Kind::Win || e.kind == sg::Kind::Lose || e.kind == sg::Kind::PlayCut || e.kind == sg::Kind::Wave ||
        e.kind == sg::Kind::Call || e.kind == sg::Kind::Objective) {
        if (e.kind == sg::Kind::Music) t["song"] = e.text, t["fade"] = e.fade;
        if (e.kind == sg::Kind::Objective) t["objective"] = e.shot, t["text"] = e.text, t["how"] = sg::howName(e.kind, e.how);
        if (e.kind == sg::Kind::Wave) t["wave"] = e.text;
        if (e.kind == sg::Kind::Call) t["call"] = e.text;
        if (e.kind == sg::Kind::PlayCut) t["cutscene"] = e.shot;
        return t;
    }
    if (e.kind == sg::Kind::Shake) {
        t["dur"] = e.dur, t["strength"] = e.strength, t["how"] = sg::howName(e.kind, e.how);
        return t;
    }
    if (e.kind == sg::Kind::Zoom) {  // (2026-12-14)
        t["dur"] = e.dur, t["ease"] = e.how == 0;
        if (e.fit > 0) {
            t["fit"] = e.fit, t["turn"] = e.look == 1;
            if (e.at) {
                t["at"] = e.at;
                if (const u32 obj = rt::worldspawn::objectOfId(e.at)) t["at_object"] = double(obj);
            }
        } else if (e.fov > 0) {
            t["fov"] = e.fov;
        }
        return t;
    }
    if (e.kind == sg::Kind::CamPath) {
        t["path"] = e.path, t["dur"] = e.dur, t["ease"] = e.how == 0, t["look"] = cs::lookName(e.kind, e.look);
        return t;
    }
    if (e.kind == sg::Kind::CamChase) {
        t["dur"] = e.dur, t["follow"] = e.at, t["smooth"] = e.smooth, t["look"] = cs::lookName(e.kind, e.look);
        if (sg::groupRow(e.at)) t["follow_group"] = cs::groupName(e.at);
        else if (const u32 obj = rt::worldspawn::objectOfId(e.at)) t["follow_object"] = double(obj);
        sol::table off = lua.create_table();
        off["x"] = e.off[0], off["y"] = e.off[1], off["z"] = e.off[2];
        t["offset"] = off;
        return t;
    }
    if (e.kind == sg::Kind::Spawn) {
        t["unit"] = e.unit, t["count"] = e.count, t["after"] = sg::howName(e.kind, e.how);
        if (e.path.empty()) t["x"] = e.pos[0], t["y"] = e.pos[1], t["z"] = e.pos[2], t["yaw"] = e.yaw;
        else t["path"] = e.path, t["ride"] = e.ride, t["speed"] = e.speed;
    }
    t["id"] = e.id;
    if (sg::groupRow(e.id)) t["group"] = cs::groupName(e.id);
    if (const u32 obj = rt::worldspawn::objectOfId(e.id)) t["object"] = double(obj);
    if (e.kind == sg::Kind::Move) t["path"] = e.path, t["speed"] = e.speed;
    if (e.action() && !e.path.empty()) t["path"] = e.path;
    if (e.action() && std::isfinite(e.height)) t["height"] = e.height;
    if (e.bar()) t["dur"] = e.dur;
    if (e.kind == sg::Kind::Fire) {
        t["rate"] = e.rate;
        if (e.at) {
            t["at"] = e.at;
            if (sg::groupRow(e.at)) t["at_group"] = cs::groupName(e.at);
            if (const u32 obj = rt::worldspawn::objectOfId(e.at)) t["at_object"] = double(obj);
        }
    }
    if (const char* how = sg::howName(e.kind, e.how)) t["how"] = how;
    if (e.kind == sg::Kind::Spin) t["flip"] = e.spin[0], t["roll"] = e.spin[1], t["turn"] = e.spin[2];
    if (e.kind == sg::Kind::Voice || e.kind == sg::Kind::Sound) t["line"] = e.line, t["volume"] = e.volume;
    if (e.kind == sg::Kind::Action) {  // (2026-12-15)
        t["action"] = e.text, t["options"] = e.opts;
        if (e.at) {
            t["at"] = e.at;
            if (sg::groupRow(e.at)) t["at_group"] = cs::groupName(e.at);
            if (const u32 obj = rt::worldspawn::objectOfId(e.at)) t["at_object"] = double(obj);
        }
    }
    return t;
}
// a graph event's fields from Lua (the ones given): "" or why (e is unchanged then)
std::string applyEvent(rt::scenegraph::Event& e, const sol::table& t, bool fresh) {
    namespace sg = rt::scenegraph;
    sg::Event n = e;
    const auto number = [&](const char* key, double& out) -> bool {
        if (!given(t, key)) return true;
        const sol::object v = t[key];
        if (v.get_type() != sol::type::number || !std::isfinite(v.as<double>())) return false;
        out = v.as<double>();
        return true;
    };
    // a flight group by its name (group.list): its GROUP row
    const auto group = [&](const char* key, u32& out) -> std::string {
        const sol::object v = t[key];
        if (!v.is<std::string>()) return std::string(key) + " is a flight group's name (group.list)";
        const std::vector<std::string> all = rt::groupctl::names();
        if (std::find(all.begin(), all.end(), v.as<std::string>()) == all.end()) return "no flight group called " + v.as<std::string>();
        out = cs::groupId(v.as<std::string>());
        return out ? "" : "too many flight group names";
    };
    const auto object = [&](const char* key, const char* idKey, u32& out) -> std::string {
        if (given(t, key)) {
            const sol::object v = t[key];
            if (v.get_type() != sol::type::number) return std::string(key) + " is an object (a handle or address)";
            if (!(out = rt::worldspawn::placedId(v.as<double>()))) return std::string(key) + " is not a placed object (world.spawn)";
        } else if (given(t, idKey)) {
            const sol::object v = t[idKey];
            if (v.get_type() != sol::type::number || !(v.as<double>() >= 1)) return std::string(idKey) + " is a placed-object id";
            out = u32(v.as<double>());
        }
        return "";
    };
    if (fresh) {
        const sol::object type = t["type"];
        if (!type.is<std::string>() || !sg::kindOf(type.as<std::string>(), n.kind))
            return "type is \"move\", \"fire\", \"boom\", \"wake\", \"freeze\", \"show\", \"hide\", \"freeze_hide\", \"land\", "
                   "\"takeoff\", \"wings\", \"drop\", \"target_move\", \"spawn\", \"text\", \"cut\", \"shake\", \"cam_path\", "
                   "\"cam_chase\", \"zoom\", \"hyperspace\", \"remove\", \"spin\", \"voice\", \"sound\" or (the mission graph) \"music\", \"win\", "
                   "\"lose\", \"cutscene\"";
        if (n.kind == sg::Kind::Spawn) n.id = 0;  // (readyEvent gives it its own)
        else if (sg::noObject(n.kind)) n.id = sg::ownRow(n.kind);
        else if (given(t, "group")) {
            if (const std::string why = group("group", n.id); !why.empty()) return why;
        } else if (const std::string why = object("object", "id", n.id); !why.empty()) {
            return why;
        }
        if (!n.id && !sg::noObject(n.kind) && n.kind != sg::Kind::Spawn) return "object (or id, or group) is missing";
        n.dur = n.kind == sg::Kind::Move || n.action() ? 0.0 : 1.0;  // (a MOVE: its path's time; LAND ...: its own; unless given)
        if (n.kind == sg::Kind::Text || n.kind == sg::Kind::Shake || n.kind == sg::Kind::CamPath || n.kind == sg::Kind::CamChase ||
            n.kind == sg::Kind::Zoom)
            n.dur = 0;  // (readyEvent: 3 s / 1 s / 5 s unless given)
    }
    if (!number("t", n.t) || !number("speed", n.speed) || !number("dur", n.dur) || !number("rate", n.rate))
        return "t, speed, dur and rate are numbers";
    if (given(t, "height")) {  // (LAND / DROP: what it sets down on; false: found there again)
        const sol::object v = t["height"];
        if (v.get_type() == sol::type::boolean && !v.as<bool>()) n.height = std::numeric_limits<double>::quiet_NaN();
        else if (!number("height", n.height)) return "height is a number (false: found where it lands)";
    }
    if (given(t, "path")) {
        const sol::object v = t["path"];
        if (!v.is<std::string>()) return "path is a path's name";
        n.path = v.as<std::string>();
    }
    if (given(t, "at") && t["at"].get_type() == sol::type::boolean && !t["at"].get<bool>()) {
        n.at = 0;  // (at = false: straight ahead again)
    } else if (given(t, "at_group")) {
        if (const std::string why = group("at_group", n.at); !why.empty()) return why;
    } else if (const std::string why = object("at", "at_id", n.at); !why.empty()) {
        return why;
    }
    // CAM CHASE (2026-12-08): what it flies with, where from, how smooth; CAM PATH / CHASE: where it looks
    if (n.kind == sg::Kind::CamChase) {
        if (given(t, "follow_group")) {
            if (const std::string why = group("follow_group", n.at); !why.empty()) return why;
        } else if (const std::string why = object("follow", "follow_id", n.at); !why.empty()) {
            return why;
        }
        if (given(t, "offset")) {
            const sol::object v = t["offset"];
            if (v.get_type() != sol::type::table) return "offset is {x, y, z} (right, up, forward of it)";
            const sol::table o = v.as<sol::table>();
            for (int i = 0; i < 3; i++) {
                const sol::object a = o[std::string(1, char('x' + i))], b = o[i + 1];
                const sol::object& c = a.get_type() == sol::type::number ? a : b;
                if (c.get_type() != sol::type::number || !std::isfinite(c.as<double>())) return "offset is {x, y, z} (right, up, forward of it)";
                n.off[i] = c.as<double>();
            }
        }
        if (!number("smooth", n.smooth)) return "smooth is a number (0 .. 1)";
    }
    if (given(t, "look")) {
        const sol::object v = t["look"];
        const int l = v.is<std::string>() ? cs::lookOf(n.kind, v.as<std::string>()) : -1;
        if (l < 0) return "look is \"target\" / \"ahead\" (cam_path) or \"object\" / \"target\" / \"ahead\" (cam_chase)";
        n.look = l;
    }
    // SPAWN, TEXT, CUT, SHAKE (2026-12-07)
    if (!number("size", n.size) || !number("fade", n.fade) || !number("strength", n.strength) || !number("yaw", n.yaw) ||
        !number("x", n.pos[0]) || !number("y", n.pos[1]) || !number("z", n.pos[2]) || !number("flip", n.spin[0]) ||
        !number("roll", n.spin[1]) || !number("turn", n.spin[2]))
        return "size, fade, strength, x, y, z, yaw, flip, roll and turn are numbers";
    for (const auto& [key, out, hi] : {std::tuple<const char*, int*, double>{"line", &n.line, 3947.0}, {"volume", &n.volume, 127.0}})
        if (double d = 0; given(t, key)) {
            if (!number(key, d) || d < 0 || d > hi) return std::string(key) + " is a number (voice line 1 - 3947, sound 0 - 521; volume 0 - 127)";
            *out = int(d);
        }
    if (double d = 0; n.kind == sg::Kind::Spin && given(t, "degrees")) {  // (the first SPIN's way: degrees about how's axis)
        if (!number("degrees", d)) return "degrees is a number";
        int a = 0;
        if (const sol::object h = t["how"]; h.is<std::string>()) a = h.as<std::string>() == "roll" ? 1 : h.as<std::string>() == "turn" ? 2 : 0;
        n.spin[0] = n.spin[1] = n.spin[2] = 0.0, n.spin[a] = d;
    }
    for (const auto& [key, out] : {std::pair<const char*, int*>{"shot", &n.shot}, {"count", &n.count}})
        if (double d = 0; given(t, key)) {
            if (!number(key, d) || d < 0 || d > 999) return std::string(key) + " is a number";
            *out = int(d);
        }
    if (double d = 0; given(t, "unit")) {
        if (!number("unit", d) || !(d >= 1 && d <= 0xFFFF)) return "unit is a class id (as world.spawn's class)";
        n.unit = u32(d);
    }
    for (const auto& [key, out] : {std::pair<const char*, std::string*>{"action", &n.text}, {"options", &n.opts}})  // (ACTION)
        if (given(t, key)) {
            const sol::object v = t[key];
            if (!v.is<std::string>()) return std::string(key) + " is a string";
            *out = v.as<std::string>();
        }
    if (given(t, "song")) {  // (MUSIC: a music name)
        const sol::object v = t["song"];
        if (!v.is<std::string>()) return "song is a music name (music.name)";
        n.text = v.as<std::string>();
    }
    if (double d = 0; given(t, "objective")) {  // (OBJECTIVE: its number)
        if (!number("objective", d) || d < 1 || d > ::rt::level::kObjectives) return "objective is 1 - 5";
        n.shot = int(d);
    }
    if (double d = 0; given(t, "cutscene")) {  // (PLAY CUTSCENE: its number)
        if (!number("cutscene", d) || d < 1 || d > 999) return "cutscene is a cutscene's number";
        n.shot = int(d);
    }
    if (given(t, "ride")) {
        if (t["ride"].get_type() != sol::type::boolean) return "ride is true or false";
        n.ride = t["ride"].get<bool>();
    }
    for (const auto& [key, out] : {std::pair<const char*, std::string*>{"text", &n.text}, {"speaker", &n.speaker}})
        if (given(t, key)) {
            const sol::object v = t[key];
            if (!v.is<std::string>()) return std::string(key) + " is a string";
            *out = v.as<std::string>();
        }
    for (const auto& [key, out] : {std::pair<const char*, u32*>{"colour", &n.colour}, {"speaker_colour", &n.speakerColour}})
        if (given(t, key)) {
            const sol::object v = t[key];
            if (v.get_type() == sol::type::number) {
                *out = u32(v.as<double>()) & 0xFFFFFFu;
            } else if (v.is<std::string>()) {
                cs::json j;
                j["c"] = v.as<std::string>();
                const u32 c = cs::colourIn(j, "c", 0xFFFFFFFFu);
                if (c == 0xFFFFFFFFu) return std::string(key) + " is \"#rrggbb\" or 0xRRGGBB";
                *out = c;
            } else {
                return std::string(key) + " is \"#rrggbb\" or 0xRRGGBB";
            }
        }
    for (const char* key : {"place", "after"})
        if (given(t, key)) {
            const sol::object v = t[key];
            if (!v.is<std::string>() || !sg::howOf(n.kind, v.as<std::string>(), n.how))
                return std::string(key) + (std::string(key) == "place" ? " is \"bottom\", \"middle\" or \"top\" (text)" : " is \"remove\" or \"stay\" (spawn)");
        }
    if (given(t, "ease")) {
        const sol::object v = t["ease"];
        if (v.get_type() != sol::type::boolean) return "ease is true or false (target_move)";
        if (n.kind == sg::Kind::TargetMove || n.kind == sg::Kind::CamPath || n.kind == sg::Kind::Zoom) n.how = v.as<bool>() ? 0 : 1;
    }
    // ZOOM (2026-12-14): fov = degrees, or fit = share of the screen (at / at_id: what; none: the TARGET FOLLOW object);
    // fov = 0 (or neither): back to the scene camera's own
    if (n.kind == sg::Kind::Zoom) {
        if (!number("fov", n.fov) || !number("fit", n.fit)) return "fov and fit are numbers";
        if (given(t, "fov")) n.fit = 0.0;
        if (given(t, "fit")) n.fov = 0.0;
        if (given(t, "turn")) {
            const sol::object v = t["turn"];
            if (v.get_type() != sol::type::boolean) return "turn is true or false (zoom)";
            n.look = v.as<bool>() ? 1 : 0;
        }
    }
    if (given(t, "how") && n.kind != sg::Kind::Spin) {  // (a spin's how only names degrees' axis: above)
        const sol::object v = t["how"];
        if (!v.is<std::string>() || !sg::howOf(n.kind, v.as<std::string>(), n.how))
            return "how is \"explode\" / \"crash\" (boom), \"up\" / \"down\" (wings) or \"land\" / \"flyby\" (drop)";
    }
    e = n;
    return "";
}

// a scene's camera: where the free camera looks from, else the camera now
cs::Cam cameraNow() {
    cs::Cam cam;
    if (cam::enabled()) {
        cam = cs::camOf(cam::view(), 0.0);
    } else if (camrig::Pose p; camrig::currentPose(p)) {
        camrig::toAngles(p, cam.x, cam.y, cam.z, cam.yaw, cam.pitch);
    }
    return cam;
}

}  // namespace

bool isEvent(const std::string& name) {
    return name == "cutscene_start" || name == "scene_start" || name == "scene_end" || name == "cutscene_end" ||
           name == "send_wave" ||  // (the mission graph's SEND WAVE: leveleditor\scripts\wave.lua)
           name == "mission_preview" ||  // (cutscene.preview_mission: "start", "stop", "cutscene" and its number)
           name == "mission_call" ||  // (its CALL: any script reacts to the name; leveleditor\scripts\train.lua)
           name == "cutscene_action" || name == "cutscene_action_skip" ||  // (ACTION: leveleditor\scripts\cutscene_actions.lua)
           name == "cutscene_move" ||  // (a MOVE starts: leveleditor\scripts\drop_cargo.lua)
           name == "challenge_wave_start" || name == "challenge_wave_end";  // (cutscene.challenge_wave: scripts\challenge.lua)
}
void addEvent(const std::string& name, const Callback& fn) { cs::s_events.push_back({name, fn}); }
void reset() {
    cs::s_events.clear();
    cs::s_timers.clear();
    cs::s_request.clear();
    if (cs::s_run.phase != cs::Phase::Off) cs::s_stopRequest = true;
}

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("cutscene");
    // ---- playing
    // cutscene.play(which [, {stand_in = id, stands_for = {id, ...}}]) (2026-12-23): placed object stand_in plays the part
    // of the first of stands_for the cutscene shows (none when it is in the cutscene itself)
    t["play"] = [](sol::object which, sol::optional<sol::table> opts) -> Result {
        const cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        cs::StandIn who;
        if (opts) {
            who.id = u32(opts->get_or("stand_in", 0.0));
            if (const sol::optional<sol::table> of = opts->get<sol::optional<sol::table>>("stands_for"))
                for (size_t i = 1; i <= of->size() && i <= 64; i++) who.of.push_back(u32(of->get_or(i, 0.0)));
            std::erase(who.of, 0u);
        }
        const Result r = queue(cs::stepsOf(*k));
        if (std::get<0>(r)) cs::s_standReq = std::move(who);
        return r;
    };
    t["play_scene"] = [](sol::object which, double s) -> Result {
        const cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        const int place = placeOf(*k, s);
        if (!place) return {false, "no such scene in cutscene " + std::to_string(k->n)};
        return queue(std::vector<cs::Step>{cs::Step{k->n, place}});
    };
    t["stop"] = [] {
        cs::s_request.clear();
        if (cs::s_run.phase == cs::Phase::Off) return false;
        cs::s_stopRequest = true;
        return true;
    };
    t["playing"] = [] { return playingNow(); };
    // cutscene.release(object) -> true, or false and why: the playing cutscene lets go of this placed object (handle /
    // address) until it ends: none of its events (MOVE, FREEZE, FIRE ...) work on it, its own path rides on (2026-12-18)
    t["release"] = [](double object) -> Result {
        if (!playingNow()) return {false, "no cutscene is playing"};
        const u32 id = rt::worldspawn::placedId(object);
        if (!id) return {false, "not a placed object (world.spawn)"};
        cs::releaseId(id);
        return {true, ""};
    };
    // cutscene.holds(object) -> true while the playing cutscene works on this placed object (its events name it, not
    // released)
    t["holds"] = [](double object) {
        const u32 id = rt::worldspawn::placedId(object);
        return playingNow() && id && ::rt::cutscene::uses(id);
    };
    // ---- REC FLIGHT (2026-12-18, cutscene.h recording) -------------------------------------------------------------
    // a placed object: id (its placed id) or object (handle / address); 0 none
    const auto placed = [](const sol::table& a) -> u32 {
        if (const sol::optional<double> v = a["id"]) {
            const u32 id = u32(*v);
            return rt::worldspawn::objectOfId(id) ? id : rt::worldspawn::placedId(*v);
        }
        if (const sol::optional<double> o = a["object"]) return rt::worldspawn::placedId(*o);
        return 0;
    };
    // the scene a take works in: n / s given (s alone: of the edited cutscene), else the edited cutscene's active scene
    const auto takeScene = [](const sol::object& n, const sol::object& s, cs::Step& at) -> std::string {
        at = cs::Step{cs::s_edit, rt::cam::activeShot()};
        if (n.valid() && n.get_type() != sol::type::lua_nil) {
            const cs::Cut* k = cutOf(n);
            if (!k) return "no such cutscene";
            at.cut = k->n;
        }
        if (s.is<double>()) {
            const cs::Cut* k = cs::cutOf(at.cut);
            at.scene = k ? placeOf(*k, s.as<double>()) : 0;
        }
        if (!cs::cutOf(at.cut) || at.scene < 1) return "no such scene (no cutscene edited, or no active scene)";
        return "";
    };
    // cutscene.record_flight{ id = placed id | object = handle, craft = "awing" | "tie_bomber" | ... (optional), cut, scene
    // (optional: the edited cutscene's active scene), stop_key = "End" (optional: the key the REC line names) } -> true,
    // or false and why: a take of that ship in that scene
    t["record_flight"] = [placed, takeScene](sol::table a) -> Result {
        const u32 id = placed(a);
        if (!id) return {false, "record_flight wants id (a placed object's id) or object"};
        cs::Step at{};
        if (const std::string why = takeScene(a["cut"], a["scene"], at); !why.empty()) return {false, why};
        std::string craft;
        if (const sol::object o = a["craft"]; o.is<std::string>()) craft = o.as<std::string>();
        else if (o.is<double>()) craft = std::to_string(int(o.as<double>()));
        std::string stopKey;
        if (const sol::optional<std::string> sk = a["stop_key"]) stopKey = *sk;
        const std::string why = cs::startTake(id, craft, at, false, "", stopKey);
        return {why.empty(), why};
    };
    // cutscene.stop_recording() -> true if a take was running: it ends on the next frame (what it recorded is kept)
    t["stop_recording"] = [] {
        if (cs::s_take.phase == cs::TakePhase::Off || cs::s_take.phase == cs::TakePhase::Ending) return false;
        cs::s_take.stop = true;
        return true;
    };
    // cutscene.is_recording() -> true from record_flight until the take ends (its start, countdown and recording)
    t["is_recording"] = [] { return ::rt::cutscene::recording(); };
    // cutscene.undo_take(id) -> true, or false and why: the puppet the last take of placed id replaced is back (none
    // before it: the take's puppet goes). Once a take
    t["undo_take"] = [](double v) -> Result {
        u32 id = u32(v);
        if (!rt::worldspawn::objectOfId(id) && rt::worldspawn::placedId(v)) id = rt::worldspawn::placedId(v);
        const auto it = std::find_if(cs::s_undo.begin(), cs::s_undo.end(), [&](const cs::Undo& u) { return u.id == id; });
        if (it == cs::s_undo.end()) return {false, "no take of #" + std::to_string(id) + " to undo"};
        cs::Scene* sc = cs::sceneAt(it->at);
        if (!sc) {
            cs::s_undo.erase(it);
            return {false, "its scene is gone"};
        }
        std::erase_if(sc->actors, [&](const cs::Actor& x) { return x.id == id; });
        if (it->had) sc->actors.push_back(std::move(it->prev));
        cs::takeShotsOut(*sc, id, nullptr);  // (the take's shots go, the ones before it come back)
        cs::takeShotsIn(*sc, it->prevShots);
        logf("cutscene", "UNDO TAKE: cutscene %d scene %d: %s back to %s", it->at.cut, it->at.scene, cs::objectLabel(id).c_str(),
             it->had ? "its track before the take" : "no puppet");
        cs::s_undo.erase(it);
        return {true, ""};
    };
    // cutscene.trim_take(id, start_s, end_s [, n, s]) -> true, or false and why: seconds cut off the start / end of placed
    // id's recorded track in that scene (default: the edited cutscene's active scene); its samples stay (0, 0: all shown)
    t["trim_take"] = [takeScene](double v, double from, double to, sol::object n, sol::object s) -> Result {
        u32 id = u32(v);
        if (!rt::worldspawn::objectOfId(id) && rt::worldspawn::placedId(v)) id = rt::worldspawn::placedId(v);
        cs::Step at{};
        if (const std::string why = takeScene(n, s, at); !why.empty()) return {false, why};
        cs::Scene* sc = cs::sceneAt(at);
        if (!sc || !cs::trimTrack(*sc, id, from, to)) return {false, "#" + std::to_string(id) + " has no recorded track in that scene"};
        return {true, ""};
    };
    // R2 SMOOTHING (2026-12-18): a take's smoothing; fields left out keep their values
    t["set_take"] = [takeScene](double v, sol::table o, sol::object n, sol::object s) -> Result {
        u32 id = u32(v);
        if (!rt::worldspawn::objectOfId(id) && rt::worldspawn::placedId(v)) id = rt::worldspawn::placedId(v);
        cs::Step at{};
        if (const std::string why = takeScene(n, s, at); !why.empty()) return {false, why};
        cs::Scene* sc = cs::sceneAt(at);
        const cs::Actor* a = nullptr;
        if (sc)
            for (const cs::Actor& x : sc->actors)
                if (x.id == id && x.track.size() > 1) a = &x;
        if (!a) return {false, "#" + std::to_string(id) + " has no recorded track in that scene"};
        cs::Smooth sm = a->smooth;
        sm.path = o.get_or("path", sm.path), sm.turn = o.get_or("turn", sm.turn), sm.roll = o.get_or("roll", sm.roll);
        sm.speed = o.get_or("speed", sm.speed), sm.maxBank = o.get_or("max_bank", sm.maxBank);
        if (const sol::optional<std::string> m = o["roll_mode"]; m) {
            if (*m != "recorded" && *m != "auto" && *m != "mix") return {false, "roll_mode is \"recorded\", \"auto\" or \"mix\""};
            sm.rollMode = *m == "auto" ? 1 : *m == "mix" ? 2 : 0;
        }
        cs::setSmooth(*sc, id, sm);
        return {true, ""};
    };
    // KEYFRAMES (2026-12-20): placed id's pose keys in a scene ([n, s]: as trim_take)
    const auto placedOf = [](double v) {
        u32 id = u32(v);
        if (!rt::worldspawn::objectOfId(id) && rt::worldspawn::placedId(v)) id = rt::worldspawn::placedId(v);
        return id;
    };
    const auto easeOf = [](const std::string& e) { return e == "linear" ? 1 : e == "hold" ? 2 : e == "smooth" ? 0 : -1; };
    t["set_key"] = [takeScene, placedOf, easeOf](double v, double time, sol::optional<sol::table> o, sol::object n, sol::object s) -> Result {
        const u32 id = placedOf(v);
        cs::Step at{};
        if (const std::string why = takeScene(n, s, at); !why.empty()) return {false, why};
        cs::Scene* sc = cs::sceneAt(at);
        if (!sc || !std::isfinite(time)) return {false, "no such scene, or time is not a number"};
        const u32 obj = rt::worldspawn::objectOfId(id);
        cs::Pose p;
        if (obj) p = cs::poseNow(obj);  // (where it stands now, unless pos / rot say)
        else if (const cs::Actor* a = cs::actorOf(*sc, id)) p = cs::poseAt(*a, time);
        else if (!o || !(*o)["pos"].valid() || !(*o)["rot"].valid()) return {false, "#" + std::to_string(id) + " is not there: give pos and rot"};
        const cs::Pose before = p;
        int ease = -1;
        if (o) {
            if (const sol::optional<sol::table> pos = (*o)["pos"]; pos)
                for (int i = 0; i < 3; i++) p.pos[i] = float(pos->get_or(i + 1, double(p.pos[i])));
            if (const sol::optional<sol::table> rot = (*o)["rot"]; rot) {
                double q[4], len = 0;
                for (int i = 0; i < 4; i++) q[i] = rot->get_or(i + 1, double(p.q[i])), len += q[i] * q[i];
                if (!(len > 1e-9) || !std::isfinite(len)) return {false, "rot is a quaternion {x, y, z, w}"};
                for (int i = 0; i < 4; i++) p.q[i] = float(q[i] / std::sqrt(len));
            }
            if (const sol::optional<std::string> e = (*o)["ease"]; e) {
                ease = easeOf(*e);
                if (ease < 0) return {false, "ease is \"smooth\", \"linear\" or \"hold\""};
            }
        }
        cs::keyFromEdit(*sc, id, time, before, p, ease);  // (ON PATH: the offset from its path there)
        return {true, ""};
    };
    t["set_keys_mode"] = [takeScene, placedOf](double v, const std::string& mode, sol::object n, sol::object s) -> Result {
        if (mode != "add" && mode != "replace") return {false, "mode is \"add\" (on its path) or \"replace\""};
        cs::Step at{};
        if (const std::string why = takeScene(n, s, at); !why.empty()) return {false, why};
        cs::Scene* sc = cs::sceneAt(at);
        const u32 id = placedOf(v);
        if (!sc || !cs::actorOf(*sc, id) || cs::actorOf(*sc, id)->keys.empty()) return {false, "#" + std::to_string(id) + " has no keys in that scene"};
        cs::setKeysMode(nullptr, *sc, id, mode == "add");
        return {true, ""};
    };
    t["remove_key"] = [takeScene, placedOf](double v, sol::optional<double> time, sol::object n, sol::object s) -> Result {
        cs::Step at{};
        if (const std::string why = takeScene(n, s, at); !why.empty()) return {false, why};
        cs::Scene* sc = cs::sceneAt(at);
        if (!sc) return {false, "no such scene"};
        const std::vector<double> times = time ? std::vector<double>{*time} : std::vector<double>{};
        if (cs::removeKeys(*sc, placedOf(v), times) == 0) return {false, "no key there"};
        return {true, ""};
    };
    t["keys"] = [takeScene, placedOf](sol::this_state ts, double v, sol::object n, sol::object s) -> sol::object {
        cs::Step at{};
        if (!takeScene(n, s, at).empty()) return sol::make_object(ts, sol::lua_nil);
        const cs::Scene* sc = cs::sceneAt(at);
        const cs::Actor* a = sc ? cs::actorOf(*sc, placedOf(v)) : nullptr;
        sol::state_view L(ts);
        sol::table list = L.create_table();
        if (a)
            for (const cs::KKey& k : a->keys) {
                sol::table e = L.create_table();
                e["t"] = k.t;
                e["pos"] = L.create_table_with(1, k.p.pos[0], 2, k.p.pos[1], 3, k.p.pos[2]);
                e["rot"] = L.create_table_with(1, k.p.q[0], 2, k.p.q[1], 3, k.p.q[2], 4, k.p.q[3]);
                e["ease"] = k.ease == 1 ? "linear" : k.ease == 2 ? "hold" : "smooth";
                list.add(e);
            }
        if (a && !a->keys.empty()) list["mode"] = a->keysMode == 1 ? "add" : "replace";
        return list;
    };
    t["copy_keys"] = [takeScene, placedOf](double from, double to, sol::optional<sol::table> o, sol::object n, sol::object s) -> Result {
        cs::Step at{};
        if (const std::string why = takeScene(n, s, at); !why.empty()) return {false, why};
        cs::Scene* sc = cs::sceneAt(at);
        const cs::Actor* a = sc ? cs::actorOf(*sc, placedOf(from)) : nullptr;
        if (!a || a->keys.empty()) return {false, "#" + std::to_string(placedOf(from)) + " has no keys in that scene"};
        const bool relative = o ? o->get_or("relative", true) : true;
        const u32 dst = placedOf(to);
        cs::Pose here = a->keys.front().p;
        if (const u32 obj = rt::worldspawn::objectOfId(dst)) here = cs::poseNow(obj);
        else if (const cs::Actor* d = cs::actorOf(*sc, dst)) here = d->start;
        cs::pasteKeys(*sc, dst, a->keys, a->keysMode, relative, here);
        return {true, ""};
    };
    t["take"] = [takeScene](sol::this_state ts, double v, sol::object n, sol::object s) -> sol::object {
        u32 id = u32(v);
        if (!rt::worldspawn::objectOfId(id) && rt::worldspawn::placedId(v)) id = rt::worldspawn::placedId(v);
        cs::Step at{};
        if (!takeScene(n, s, at).empty()) return sol::make_object(ts, sol::lua_nil);
        const cs::Scene* sc = cs::sceneAt(at);
        if (sc)
            for (const cs::Actor& a : sc->actors)
                if (a.id == id && a.track.size() > 1) {
                    sol::state_view L(ts);
                    sol::table r = L.create_table();
                    r["path"] = a.smooth.path, r["turn"] = a.smooth.turn, r["roll"] = a.smooth.roll, r["speed"] = a.smooth.speed;
                    r["max_bank"] = a.smooth.maxBank;
                    r["roll_mode"] = a.smooth.rollMode == 1 ? "auto" : a.smooth.rollMode == 2 ? "mix" : "recorded";
                    r["from"] = cs::trackFrom(a), r["to"] = cs::trackTo(a), r["samples"] = a.track.size();
                    return r;
                }
        return sol::make_object(ts, sol::lua_nil);
    };
    t["current"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        if (cs::s_run.phase != cs::Phase::Scene || cs::s_run.scene <= 0)
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, sol::lua_nil)};
        return {sol::make_object(ts, cs::s_run.cut), sol::make_object(ts, cs::s_run.scene)};
    };
    t["time"] = []() -> sol::optional<double> {
        return cs::s_run.phase == cs::Phase::Scene ? sol::optional<double>(cs::s_run.t) : sol::nullopt;
    };
    t["at"] = [](double seconds, sol::protected_function fn) -> Result {
        if (cs::s_run.phase != cs::Phase::Scene || cs::s_run.scene <= 0) return {false, "no scene is showing"};
        if (!std::isfinite(seconds)) return {false, "seconds is a number"};
        if (cs::s_timers.size() >= 256) return {false, "too many cutscene.at timers"};
        cs::s_timers.push_back({cs::s_run.cut, cs::s_run.scene, std::max(seconds, 0.0), makeCallback(fn)});
        return {true, ""};
    };
    t["entrance"] = [](sol::this_state ts) {
        sol::table out = sol::state_view(ts).create_table();
        int i = 1;
        for (const cs::Cut& k : cs::s_cuts)
            if (k.entrance) out[i++] = k.n;
        return out;
    };
    // ---- the cutscenes
    t["list"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table out = lv.create_table();
        int i = 1;
        for (const cs::Cut& k : cs::s_cuts) out[i++] = cutTable(lv, k);
        return out;
    };
    t["get"] = [](sol::object which, sol::this_state ts) -> sol::object {
        const cs::Cut* k = cutOf(which);
        if (!k) return sol::make_object(ts, sol::lua_nil);
        return sol::object(cutTable(sol::state_view(ts), *k));
    };
    t["new"] = [](sol::optional<sol::table> settings, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const auto fail = [&](const std::string& why) {
            return std::tuple<sol::object, sol::object>{sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        };
        if (!inMission()) return fail("not in a mission");
        cs::Cut k;
        k.n = cs::nextNumber();
        if (settings)
            if (const std::string why = applyCut(k, *settings); !why.empty()) return fail(why);
        cs::s_cuts.push_back(std::move(k));
        const int n = cs::s_cuts.back().n;
        logf("cutscene", "cutscene %d made", n);
        return {sol::make_object(ts, n), sol::make_object(ts, sol::lua_nil)};
    };
    t["set"] = [](sol::object which, const sol::table& settings) -> Result {
        cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        if (const std::string why = applyCut(*k, settings); !why.empty()) return {false, why};
        return {true, ""};
    };
    t["remove"] = [](sol::object which) -> Result {
        const cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        if (playingNow()) return {false, "a cutscene is playing"};
        const int n = k->n;
        cs::s_cuts.erase(cs::s_cuts.begin() + cs::findCut(n));
        logf("cutscene", "cutscene %d removed", n);
        if (cs::s_edit == n) {  // (the editor goes on with the next one, else the one before)
            int next = 0;
            for (const cs::Cut& o : cs::s_cuts)  // (in number order)
                if (o.n > n) {
                    next = o.n;
                    break;
                }
            if (!next && !cs::s_cuts.empty()) next = cs::s_cuts.back().n;
            cs::s_edit = next;
            if (cs::s_loaded) cs::pushShots();
        }
        return {true, ""};
    };
    t["edit"] = [](sol::object which) -> sol::optional<int> {
        if (which.valid() && which.get_type() != sol::type::lua_nil && !playingNow()) {
            if (const cs::Cut* k = cutOf(which); k && k->n != cs::s_edit) {
                cs::s_edit = k->n;
                if (cs::s_loaded) cs::pushShots();
            }
        }
        return cs::cutOf(cs::s_edit) ? sol::optional<int>(cs::s_edit) : sol::nullopt;
    };
    // ---- the scenes of a cutscene
    t["add_scene"] = [](sol::object which, sol::optional<sol::table> settings, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const auto fail = [&](const std::string& why) {
            return std::tuple<sol::object, sol::object>{sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        };
        cs::Cut* k = cutOf(which);
        if (!k) return fail("no such cutscene");
        if (playingNow()) return fail("a cutscene is playing");
        cs::Scene s;
        s.cam = cameraNow();
        if (settings)
            if (const std::string why = applyScene(s, *settings); !why.empty()) return fail(why);
        k->scenes.push_back(s);
        if (cs::s_loaded && k->n == cs::s_edit) cam::addShot(cs::poseOf(s.cam));
        const int place = int(k->scenes.size());
        logf("cutscene", "cutscene %d: scene %d added", k->n, place);
        return {sol::make_object(ts, place), sol::make_object(ts, sol::lua_nil)};
    };
    t["set_scene"] = [](sol::object which, double s, const sol::table& settings) -> Result {
        cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        const int place = placeOf(*k, s);
        if (!place) return {false, "no such scene in cutscene " + std::to_string(k->n)};
        cs::Scene& sc = k->scenes[size_t(place - 1)];
        if (const std::string why = applyScene(sc, settings); !why.empty()) return {false, why};
        if (const sol::object g = settings["target"]; g.is<std::string>() && g.as<std::string>() == "here") cs::s_targetHere = cs::Step{k->n, place};
        if (cs::s_loaded && k->n == cs::s_edit) cam::setShot(place, cs::poseOf(sc.cam));
        return {true, ""};
    };
    // cutscene.trim(n [, s]) -> { {s, length}, ... }: the scenes trimmed (all of n's, or scene s)
    t["trim"] = [](sol::object which, sol::optional<double> s, sol::this_state ts) -> sol::object {
        cs::Cut* k = cutOf(which);
        if (!k || playingNow()) return sol::make_object(ts, sol::lua_nil);
        const int only = s ? placeOf(*k, *s) : 0;
        if (s && !only) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int n = 1;
        for (size_t i = 0; i < k->scenes.size(); i++) {
            if ((only && int(i + 1) != only) || !cs::trimScene(k->scenes[i])) continue;
            sol::table r = lua.create_table();
            r["s"] = int(i + 1), r["length"] = k->scenes[i].length;
            out[n++] = r;
            logf("cutscene", "cutscene %d scene %zu: trimmed to %.1f s", k->n, i + 1, k->scenes[i].length);
        }
        return out;
    };
    t["remove_scene"] = [](sol::object which, double s) -> Result {
        cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        const int place = placeOf(*k, s);
        if (!place) return {false, "no such scene in cutscene " + std::to_string(k->n)};
        if (playingNow()) return {false, "a cutscene is playing"};
        k->scenes.erase(k->scenes.begin() + (place - 1));
        if (cs::s_loaded && k->n == cs::s_edit) cam::removeShot(place);
        logf("cutscene", "cutscene %d: scene %d removed", k->n, place);
        return {true, ""};
    };
    // ---- puppets
    t["puppet"] = [](sol::object which, double s, sol::object object, sol::optional<bool> on) -> Result {
        cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        const int place = placeOf(*k, s);
        if (!place) return {false, "no such scene in cutscene " + std::to_string(k->n)};
        if (object.is<std::string>()) {  // a flight group (group.*) by its name: its pose now is its start in the scene
            const std::string name = object.as<std::string>();
            std::vector<cs::GroupStart>& gs = k->scenes[size_t(place - 1)].groups;
            const auto it = std::find_if(gs.begin(), gs.end(), [&](const cs::GroupStart& g) { return g.name == name; });
            if (!on.value_or(true)) {
                if (it == gs.end()) return {false, "not a flight group of that scene"};
                gs.erase(it);
                logf("cutscene", "cutscene %d scene %d: flight group %s is no puppet", k->n, place, name.c_str());
                return {true, ""};
            }
            cs::GroupStart g;
            g.name = name;
            if (!rt::groupctl::pose(name, g.pos, g.rot)) return {false, "no flight group called " + name};
            if (it != gs.end()) {
                *it = g;  // (again: its start is where it is now)
                return {true, ""};
            }
            if (gs.size() >= 32) return {false, "32 flight groups in a scene at most"};
            gs.push_back(g);
            cs::groupId(name);
            logf("cutscene", "cutscene %d scene %d: flight group %s is a puppet", k->n, place, name.c_str());
            return {true, ""};
        }
        if (object.get_type() != sol::type::number) return {false, "object is a placed object (handle / address) or a flight group's name"};
        const u32 id = rt::worldspawn::placedId(object.as<double>());
        if (!id) return {false, "not a placed object (world.spawn)"};
        std::vector<cs::Actor>& actors = k->scenes[size_t(place - 1)].actors;
        const auto it = std::find_if(actors.begin(), actors.end(), [&](const cs::Actor& a) { return a.id == id; });
        const u32 obj = rt::worldspawn::objectOfId(id);
        if (!on.value_or(true)) {
            if (it == actors.end()) return {false, "not a puppet of that scene"};
            actors.erase(it);
            if (obj && rt::worldspawn::isPuppet(obj) && !playingNow()) rt::worldspawn::requestPuppet(obj, false);
            logf("cutscene", "cutscene %d scene %d: object %u is no puppet", k->n, place, id);
            return {true, ""};
        }
        if (!obj) return {false, "it was destroyed"};
        if (it != actors.end()) {
            it->start = cs::poseNow(obj);  // (again: its start is where it is now; its track stays)
            return {true, ""};
        }
        if (actors.size() >= 64) return {false, "64 puppets in a scene at most"};
        cs::Actor a;
        a.id = id;
        a.start = cs::poseNow(obj);
        actors.push_back(a);
        logf("cutscene", "cutscene %d scene %d: object %u is a puppet", k->n, place, id);
        return {true, ""};
    };
    t["puppets"] = [](sol::object which, double s, sol::this_state ts) -> sol::object {
        const cs::Cut* k = cutOf(which);
        const int place = k ? placeOf(*k, s) : 0;
        if (!place) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const cs::Actor& a : k->scenes[size_t(place - 1)].actors) {
            sol::table e = lua.create_table();
            e["id"] = a.id;
            if (const u32 obj = rt::worldspawn::objectOfId(a.id)) e["object"] = double(obj);
            e["moves"] = cs::moves(a);
            out[i++] = e;
        }
        for (const cs::GroupStart& g : k->scenes[size_t(place - 1)].groups) {
            sol::table e = lua.create_table();
            e["group"] = g.name;
            out[i++] = e;
        }
        return out;
    };
    // ---- the scene graph
    t["events"] = [](sol::object which, double s, sol::this_state ts) -> sol::object {
        const cs::Cut* k = cutOf(which);
        const int place = k ? placeOf(*k, s) : 0;
        if (!place) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        const std::vector<rt::scenegraph::Event>& list = k->scenes[size_t(place - 1)].events;
        for (size_t i = 0; i < list.size(); i++) out[i + 1] = eventTable(lua, list[i], i);
        return out;
    };
    t["add_event"] = [](sol::object which, double s, const sol::table& def, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        const auto fail = [&](const std::string& why) {
            return std::tuple<sol::object, sol::object>{sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        };
        cs::Cut* k = cutOf(which);
        if (!k) return fail("no such cutscene");
        const int place = placeOf(*k, s);
        if (!place) return fail("no such scene in cutscene " + std::to_string(k->n));
        rt::scenegraph::Event e;
        if (const std::string why = applyEvent(e, def, true); !why.empty()) return fail(why);
        size_t at = 0;
        if (const std::string why = cs::addEvent(k->scenes[size_t(place - 1)], e, &at); !why.empty()) return fail(why);
        return {sol::make_object(ts, int(at + 1)), sol::make_object(ts, sol::lua_nil)};
    };
    t["set_event"] = [](sol::object which, double s, double i, const sol::table& def) -> Result {
        cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        const int place = placeOf(*k, s);
        if (!place) return {false, "no such scene in cutscene " + std::to_string(k->n)};
        std::vector<rt::scenegraph::Event>& list = k->scenes[size_t(place - 1)].events;
        if (!(i >= 1 && i <= double(list.size()))) return {false, "no such event"};
        rt::scenegraph::Event e = list[size_t(i - 1)];
        if (const std::string why = applyEvent(e, def, false); !why.empty()) return {false, why};
        if (const std::string why = cs::readyEvent(e); !why.empty()) return {false, why};
        list[size_t(i - 1)] = e;
        return {true, ""};
    };
    t["remove_event"] = [](sol::object which, double s, double i) -> Result {
        cs::Cut* k = cutOf(which);
        if (!k) return {false, "no such cutscene"};
        const int place = placeOf(*k, s);
        if (!place) return {false, "no such scene in cutscene " + std::to_string(k->n)};
        std::vector<rt::scenegraph::Event>& list = k->scenes[size_t(place - 1)].events;
        if (!(i >= 1 && i <= double(list.size()))) return {false, "no such event"};
        list.erase(list.begin() + std::ptrdiff_t(i - 1));
        return {true, ""};
    };
    // ---- right-click ADD EVENT (2026-12-11: "right click an object -> add event -> onDamage / OnFriendlyHit /
    // onDeath, then it opens the sound menu"): the same mission graph timelines (ON DAMAGE / ON FRIENDLY FIRE, mission
    // .json), filled from a panel (the level editor's object panel) instead of the graph
    namespace sg = rt::scenegraph;
    // cutscene.mission_cues(id): the ON DAMAGE / ON FRIENDLY FIRE timelines watching placed object `id` (0: ON FRIENDLY
    // FIRE on any friendly): { {cue (its number), when = "damage" | "death" | "friendly", health, again,
    //   events = { {i, t, type, line, volume, action, options}, ... } }, ... }
    // cutscene.mission_cues(id, wave): also the ON WAVE DESTROYED timelines of that ATTACK wave (when = "wave", wave)
    // cutscene.mission_cues(card, n, "lost"): the ON OBJECTIVE LOST timeline of that objective card and number (when =
    // "lost", card, lost)
    // cutscene.mission_cues(0, n, "challenge"): the ON CHALLENGE WAVE n START / END timelines (when = "challenge_start" /
    // "challenge_end", wave)
    t["mission_cues"] = [](double id, sol::optional<double> wave, sol::optional<std::string> kind, sol::this_state ts) {
        sol::table out = sol::state_view(ts).create_table();
        int n = 1;
        const int w = int(wave.value_or(0));
        const bool chal = kind.value_or("") == "challenge", lost = kind.value_or("") == "lost";
        for (size_t i = 0; i < cs::s_cues.size(); i++) {
            const auto& q = cs::s_cues[i];
            if (q.allOf || q.objs || q.first || !cs::inSequence(q)) continue;  // (not listed here; another sequence's)
            if ((q.lost != 0) != lost || (lost && (q.card != int(id) || q.lost != w))) continue;
            if (!lost && (q.wave ? !(w && q.wave == w && (q.cw != 0) == chal) : q.id != u32(id))) continue;
            sol::table r = sol::state_view(ts).create_table();
            r["cue"] = int(i + 1), r["seq"] = q.seq;
            r["when"] = q.cw == 1 ? "challenge_start" : q.cw == 2 ? "challenge_end" : q.wave ? "wave" : q.lost ? "lost" : q.ff ? "friendly" : q.pct == 0 ? "death" : "damage";
            r["health"] = q.pct, r["again"] = q.again, r["wave"] = q.wave;
            if (q.lost) r["card"] = q.card, r["lost"] = q.lost;
            sol::table ev = sol::state_view(ts).create_table();
            for (size_t k = 0; k < q.scene.events.size(); k++) {
                const sg::Event& e = q.scene.events[k];
                sol::table x = sol::state_view(ts).create_table();
                x["i"] = int(k + 1), x["t"] = e.t, x["type"] = sg::kindName(e.kind);
                if (e.kind == sg::Kind::Voice || e.kind == sg::Kind::Sound) x["line"] = e.line, x["volume"] = e.volume;
                if (e.kind == sg::Kind::Text) x["text"] = e.text, x["dur"] = e.dur, x["place"] = std::string(sg::howName(e.kind, e.how));
                if (e.kind == sg::Kind::Music) x["song"] = e.text, x["fade"] = e.fade;
                if (e.kind == sg::Kind::Call || e.kind == sg::Kind::Wave) x["name"] = e.text;
                if (e.kind == sg::Kind::PlayCut) x["cutscene"] = e.shot;
                if (e.kind == sg::Kind::Action) x["action"] = e.text, x["options"] = e.opts;
                ev[int(k + 1)] = x;
            }
            r["events"] = ev;
            out[n++] = r;
        }
        return out;
    };
    // cutscene.add_mission_event{id, when = "damage" | "death" | "friendly", health = 50 (damage), again = 0 (friendly),
    //   kind = "voice" | "sound" | "cutscene" | "win" | "lose" | "action", line, volume = 64, action = name, options =
    //   "k=v, ..." (kind "action": an ACTION on the object, or a world one)}: onto the timeline for that object and moment (made if there is
    //   none), after its last VOICE / SOUND (a voice line's length later). true, its cue number / false, why
    // (when = "wave", wave = n: ON WAVE n DESTROYED; id not needed)
    // (2026-12-23) kind = "text" / "music": the fields of cutscene.add_event's (text, place, dur ... / song, fade). t = seconds
    // after the timeline starts (none: after its last VOICE / SOUND)
    // (when = "lost", card, lost = n: ON OBJECTIVE LOST, n of that objective card's ships gone; id not needed; seq = 0: in
    // every sequence. kind = "none": only the timeline, made if there is none)
    t["add_mission_event"] = [](sol::table a) -> Result {
        const std::string when = a.get_or<std::string>("when", "damage"), kind = a.get_or<std::string>("kind", "voice");
        const int cw = when == "challenge_start" ? 1 : when == "challenge_end" ? 2 : 0;
        const int lost = when == "lost" ? std::clamp(a.get_or("lost", 1), 1, 999) : 0, card = lost ? a.get_or("card", 0) : 0;
        if (when != "damage" && when != "death" && when != "friendly" && when != "wave" && !cw && !lost)
            return {false, "when: damage, death, friendly, wave, lost, challenge_start or challenge_end"};
        if (lost && card < 1) return {false, "card: which objective card (its key)"};
        const bool none = kind == "none";
        const bool made = kind == "text" || kind == "music";  // (filled as add_event's are)
        if (!none && !made && kind != "voice" && kind != "sound" && kind != "cutscene" && kind != "win" && kind != "lose" && kind != "action")
            return {false, "kind: voice, sound, text, music, cutscene, win, lose, action or none"};
        const sol::optional<double> at = a["t"];
        if (at && !std::isfinite(*at)) return {false, "t is a number (seconds)"};
        const int wave = when == "wave" || cw ? std::clamp(a.get_or("wave", 1), 1, 99) : 0;
        const u32 id = wave || lost ? 0u : u32(a.get_or("id", 0.0));
        if (!id && when != "friendly" && !wave && !lost) return {false, "which object (its placed id)"};
        const bool ff = when == "friendly";
        const int pct = when == "death" ? 0 : std::clamp(a.get_or("health", 50), 1, 99);
        const int again = std::clamp(a.get_or("again", 0), 0, 600);
        cs::loadLines();
        sg::Event e;
        e.kind = kind == "voice" ? sg::Kind::Voice : kind == "sound" ? sg::Kind::Sound : kind == "cutscene" ? sg::Kind::PlayCut
               : kind == "win" || none ? sg::Kind::Win : kind == "lose" ? sg::Kind::Lose : sg::Kind::Action;
        if (e.kind == sg::Kind::Action && !made) {  // (on the object itself; a world one runs whatever is left of it)
            e.text = a.get_or<std::string>("action", "");
            e.opts = a.get_or<std::string>("options", "");
            if (e.text.empty()) return {false, "action: which one (a name from cutscene.set_actions)"};
            if (!id && !cs::worldAction(e.text)) return {false, "action " + e.text + " needs an object"};
            e.id = id ? id : sg::kTextRow;  // (no object: a world one sits on the TEXT row, as VOICE and WIN)
        }
        e.line = a.get_or("line", e.kind == sg::Kind::Voice ? 1 : 0);
        e.volume = std::clamp(a.get_or("volume", 64), 0, 127);
        if (e.kind == sg::Kind::PlayCut) {  // (PLAY CUTSCENE: its number; the mission clock waits while it plays)
            e.shot = a.get_or("cutscene", 0);
            if (!cs::cutOf(e.shot)) return {false, "no cutscene " + std::to_string(e.shot)};
        }
        if (made) {
            sol::table d = sol::state_view(a.lua_state()).create_table();
            for (const auto& [k, v] : a) d[k] = v;
            d["type"] = kind, d["at"] = sol::lua_nil;
            e = sg::Event{};
            if (const std::string why = applyEvent(e, d, true); !why.empty()) return {false, why};
        }
        if (const std::string why = cs::readyEvent(e); !why.empty()) return {false, why};
        // the timeline: the one for this object and moment, else a new one
        auto it = std::find_if(cs::s_cues.begin(), cs::s_cues.end(), [&](const auto& q) {
            return !q.allOf && !q.objs && !q.first && cs::inSequence(q) && q.wave == wave && q.cw == cw && q.lost == lost && q.card == card && q.id == id &&
                   q.ff == ff && (ff || wave || lost || q.pct == pct);
        });
        if (it == cs::s_cues.end()) {
            if (cs::s_cues.size() >= 64) return {false, "64 ON DAMAGE / ON FRIENDLY FIRE timelines at most"};
            cs::Cue q;
            q.seq = cs::s_seqs > 1 ? cs::s_seq : 0;  // (made while a sequence shows: in it only)
            if (a["seq"].valid()) q.seq = std::clamp(a.get_or("seq", 0), 0, 99);
            q.lost = lost, q.card = card;
            q.id = id, q.ff = ff, q.wave = wave, q.cw = cw, q.pct = ff || wave || lost ? 50 : pct, q.again = ff ? again : 0;
            cs::s_cues.push_back(std::move(q));
            it = cs::s_cues.end() - 1;
        } else if (ff) {
            it->again = again;
        }
        if (none) return {true, ""};
        // after the last VOICE / SOUND on it (a voice line: when its words end), so they don't talk over each other (and a
        // PLAY CUTSCENE or WIN / LOSE comes after the lines before it are spoken)
        double t0 = 0;
        for (const sg::Event& o : it->scene.events) {
            if (o.kind != sg::Kind::Voice && o.kind != sg::Kind::Sound) continue;
            double len = 0.5;
            if (o.kind == sg::Kind::Voice && cs::s_voiceList)
                for (const sg::Line& l : *cs::s_voiceList)
                    if (l.id == o.line && l.secs > 0) len = l.secs + 0.3;
            t0 = std::max(t0, o.t + len);
        }
        e.t = std::clamp(at.value_or(t0), 0.0, 600.0);
        const std::string what = kind + " " + (e.kind == sg::Kind::Action || made ? e.text : std::to_string(e.kind == sg::Kind::PlayCut ? e.shot : e.line));
        if (wave)
            logf("cutscene", "mission graph: %s added to ON %sWAVE %d %s (at %.1f s)", what.c_str(), cw ? "CHALLENGE " : "", wave,
                 cw == 1 ? "START" : cw == 2 ? "END" : "DESTROYED", e.t);
        else if (lost)
            logf("cutscene", "mission graph: %s added to ON OBJECTIVE LOST, card %d, %d lost (at %.1f s)", what.c_str(), card, lost, e.t);
        else
            logf("cutscene", "mission graph: %s added to %s of placed #%u (at %.1f s)", what.c_str(),
                 ff ? "ON FRIENDLY FIRE" : pct == 0 ? "ON DEATH" : "ON DAMAGE", id, e.t);
        it->scene.events.push_back(std::move(e));
        return {true, ""};
    };
    // cutscene.wave_destroyed(n): every flight group of ATTACK wave n is shot down (scripts\attack.lua calls it): its
    // ON WAVE DESTROYED timelines go off (once a play)
    t["wave_destroyed"] = [](double n) {
        const int w = int(n);
        if (w < 1 || w > 99 || std::find(cs::s_wavesDown.begin(), cs::s_wavesDown.end(), w) != cs::s_wavesDown.end()) return;
        cs::s_wavesDown.push_back(w);
        logf("cutscene", "wave %d destroyed (every ATTACK group of it shot down)", w);
    };
    // cutscene.objective_lost(card, n) (2026-12-23): n of objective card `card`'s ships are gone (scripts\objectives.lua
    // counts them). Its ON OBJECTIVE LOST timelines for 1 to n go off (each once a play)
    t["objective_lost"] = [](double card, double n) {
        const int k = int(card), lost = int(n);
        if (k < 1 || lost < 1) return;
        const auto it = std::find_if(cs::s_lost.begin(), cs::s_lost.end(), [&](const auto& l) { return l.first == k; });
        if (it == cs::s_lost.end()) cs::s_lost.emplace_back(k, lost);
        else it->second = std::max(it->second, lost);
    };
    // cutscene.set_loss_cards({ {key, name}, ... }): those cards' names, for the mission graph's own words
    t["set_loss_cards"] = [](sol::table list) {
        cs::s_lossCards.clear();
        for (size_t i = 1; i <= list.size() && i <= 64; i++)
            if (const sol::optional<sol::table> r = list.get<sol::optional<sol::table>>(i))
                cs::s_lossCards.emplace_back(r->get_or("key", 0), r->get_or("name", std::string()));
    };
    // cutscene.challenge_wave(n, "start" | "end" [, {index, total, how}]) (2026-12-18): a challenge map's wave n started
    // (its enemies sent) / ended (how "cleared" | "skipped"); scripts\challenge.lua calls it. Its ON CHALLENGE WAVE n
    // START / END timelines go off (once a play), and every mod's events.on("challenge_wave_start" / "challenge_wave_end")
    // gets (n, index, total, how)
    t["challenge_wave"] = [](double n, std::string at, sol::optional<sol::table> info) -> Result {
        const int w = int(n);
        if (w < 1 || w > 99) return {false, "wave: 1-99"};
        if (at != "start" && at != "end") return {false, "at: start or end"};
        const int key = w + (at == "end" ? 200 : 100);
        if (std::find(cs::s_wavesDown.begin(), cs::s_wavesDown.end(), key) != cs::s_wavesDown.end()) return {false, "already went off this play"};
        cs::s_wavesDown.push_back(key);
        double index = w, total = 0;
        std::string how = at == "end" ? "cleared" : "";
        if (info) {
            index = info->get_or("index", index), total = info->get_or("total", total);
            how = info->get_or<std::string>("how", how);
        }
        logf("cutscene", "challenge wave %d %s (%s)", w, at.c_str(), how.c_str());
        cs::emit(at == "end" ? "challenge_wave_end" : "challenge_wave_start", double(w), index, total, how);
        return {true, ""};
    };
    // cutscene.remove_mission_event(cue, i): takes event i off timeline `cue` (mission_cues' numbers); a timeline left
    // with no events goes too
    t["remove_mission_event"] = [](double cue, double i) -> Result {
        if (!(cue >= 1 && cue <= double(cs::s_cues.size()))) return {false, "no such timeline"};
        auto& ev = cs::s_cues[size_t(cue - 1)].scene.events;
        if (!(i >= 1 && i <= double(ev.size()))) return {false, "no such event"};
        ev.erase(ev.begin() + std::ptrdiff_t(i - 1));
        if (ev.empty()) {
            cs::s_cues.erase(cs::s_cues.begin() + std::ptrdiff_t(cue - 1));
            cs::s_missionShow = 1;
        }
        return {true, ""};
    };
    // cutscene.set_mission_event(cue, i, def) (2026-12-23): changes the fields given of event i on timeline cue (numbers from
    // mission_cues), as set_event does for a scene's: t, text, place, dur, song, fade, line, volume, action, options ...
    t["set_mission_event"] = [](double cue, double i, const sol::table& def) -> Result {
        if (!(cue >= 1 && cue <= double(cs::s_cues.size()))) return {false, "no such timeline"};
        auto& ev = cs::s_cues[size_t(cue - 1)].scene.events;
        if (!(i >= 1 && i <= double(ev.size()))) return {false, "no such event"};
        sg::Event e = ev[size_t(i - 1)];
        if (const std::string why = applyEvent(e, def, false); !why.empty()) return {false, why};
        if (const std::string why = cs::readyEvent(e); !why.empty()) return {false, why};
        e.t = std::clamp(e.t, 0.0, 600.0);
        ev[size_t(i - 1)] = e;
        return {true, ""};
    };
    // cutscene.get_mission_timeline(cue) (2026-12-23) -> timeline cue's events as text (JSON, as mission.json keeps them), nil:
    // no such timeline. cutscene.set_mission_timeline(cue, text | nil): that timeline's events replaced by a text's (nil or
    // none: the timeline goes). For undo, and to carry a timeline's events to another moment (add_mission_event{kind = "none"}
    // makes the empty one)
    t["get_mission_timeline"] = [](double cue) -> sol::optional<std::string> {
        if (!(cue >= 1 && cue <= double(cs::s_cues.size()))) return sol::nullopt;
        const cs::json j = cs::sceneToJson(cs::s_cues[size_t(cue - 1)].scene);
        cs::json o = cs::json::object();
        o["events"] = j.contains("events") && j["events"].is_array() ? j["events"] : cs::json::array();
        return o.dump(-1, ' ', false, cs::json::error_handler_t::replace);
    };
    t["set_mission_timeline"] = [](double cue, sol::optional<std::string> text) -> Result {
        if (!(cue >= 1 && cue <= double(cs::s_cues.size()))) return {false, "no such timeline"};
        cs::Scene sc;
        if (text) {
            const cs::json j = cs::json::parse(*text, nullptr, false);
            if (!j.is_object() || !j.contains("events") || !j["events"].is_array()) return {false, "not a timeline's text"};
            sc = cs::sceneFromJson(j);
        }
        if (sc.events.empty()) {
            cs::s_cues.erase(cs::s_cues.begin() + std::ptrdiff_t(cue - 1));
            cs::s_missionShow = 1;
        } else {
            cs::s_cues[size_t(cue - 1)].scene = std::move(sc);
        }
        return {true, ""};
    };
    // cutscene.set_sequence(n [, count [, cutscene]]): the mission graph is in sequence n of count (a mission in parts):
    // playing, the timelines of the one before stop and SEQ n START's begins once the player has control; editing, the
    // graph shows n's. cutscene: what a REAL PLAY that starts at n (2 and up) begins with instead of the entrance ones
    t["set_sequence"] = [](double n, sol::optional<double> count, sol::optional<double> cut) {
        const int at = int(std::clamp(n, 1.0, 99.0));
        cs::setSequence(at, std::max(at, int(std::clamp(count.value_or(cs::s_seqs), 1.0, 99.0))), int(std::clamp(cut.value_or(0.0), 0.0, 9999.0)));
    };
    t["get_sequence"] = []() { return std::make_tuple(cs::s_seq, cs::s_seqs); };
    // cutscene.drop_sequence(n): sequence n deleted: its START timeline goes, the later sequences' timelines move down
    t["drop_sequence"] = [](double n) {
        if (n >= 1 && n <= 99) cs::dropSequence(int(n));
    };
    // cutscene.mission_time(): the mission graph's clock (seconds since the player got control, not counting cutscenes
    // and pauses), or nil before that / when nothing is played
    t["mission_time"] = []() -> sol::optional<double> {
        if (cs::s_missionT < 0) return sol::nullopt;
        return cs::s_missionT;
    };
    // cutscene.preview_mission() (2026-12-23): the mission graph runs in the editor's PLAY (after editor.play_scene) from
    // 0 s; its WIN, LOSE and PLAY CUTSCENE are only told. Ends with editor.stop_scene. While it runs the camera's world
    // pause (camera.set_pause_world, Space) stops the world and the clock. cutscene.is_preview() -> on, paused
    t["preview_mission"] = []() -> Result {
        if (!::rt::worldspawn::scenePlaying()) return {false, "editor.play_scene first"};
        cam::setWorldPaused(false);
        cs::s_preview = true, cs::s_previewSong = false;
        return {true, ""};
    };
    t["is_preview"] = []() { return std::make_tuple(cs::s_preview, cs::s_preview && cam::pauseWorld()); };
}

}  // namespace rt::lua::cutscene
