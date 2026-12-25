// The Hangar Bay: a copied hangar as its own screen (hangar_bay.h). 2026-12-11.
#include "hangar_bay.h"

#include "camera_rig.h"
#include "custom_level.h"
#include "lua_core.h"
#include "runtime.h"

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_mouse.h>
#include <SDL3/SDL_video.h>
#include <aurora/input.hpp>
#include <imgui.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace rt::hangarbay {
namespace {

namespace fs = std::filesystem;
constexpr const char* kRig = "hangarbay";
constexpr const char* kPrefix = "hangarbay/";  // (the built-in folder leveleditor\hangarbay: its level ids)
constexpr double kDeg = 3.14159265358979323846 / 180.0;
constexpr double kFov = 50.0;          // vertical, degrees
constexpr double kSpin = 0.3;          // degrees per pixel dragged
constexpr double kMaxPitch = 85.0;
constexpr double kRoomGap = 0.5;      // how near the eye may come to the bay's floor or ceiling
constexpr float kClickSlop = 5.f;      // pixels a press may move and still be a click

struct V3 {
    double x = 0, y = 0, z = 0;
};
V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
V3 operator*(V3 a, double k) { return {a.x * k, a.y * k, a.z * k}; }
double dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
V3 norm(V3 a) {
    const double l = std::sqrt(dot(a, a));
    return l > 1e-9 ? a * (1.0 / l) : V3{0, 0, 1};
}
V3 forward(double yawDeg, double pitchDeg) {
    const double y = yawDeg * kDeg, p = pitchDeg * kDeg;
    return {std::sin(y) * std::cos(p), std::sin(p), std::cos(y) * std::cos(p)};
}

// the orbit: round pivot at dist, looking along yaw / pitch (degrees; yaw 0 looks along +z)
struct Orbit {
    V3 pivot;
    double yaw = 215, pitch = -18, dist = 20, minDist = 1, maxDist = 400;
    double lo = -1e9, hi = 1e9;  // the eye stays between these heights (the bay's floor and ceiling)
    bool free = false;           // panned (Shift + drag): the room's floor and ceiling no longer hold the eye
};

std::mutex s_mu;
std::atomic<bool> s_on{false}, s_dragFlag{false};
std::string s_id;              // the bay level the camera was taken for (game thread)
std::string s_bayId;           // the bay whose level.json "bay" is read (s_mu): Lua's level_start runs before frame takes the camera
Orbit s_want, s_shown;         // (s_mu)
double s_smooth = 0.35;        // seconds (s_mu)
bool s_snap = true;            // the next frame jumps to s_want (s_mu)
// the bay's own numbers from its level.json "bay" (s_mu)
V3 s_spot;
bool s_haveSpot = false;
double s_floor = 0, s_ceiling = 0;
bool s_haveFloor = false, s_haveCeiling = false;
// input (event thread -> game thread) (s_mu)
double s_dragDx = 0, s_dragDy = 0, s_wheel = 0, s_zoomDrag = 0, s_panDx = 0, s_panDy = 0;
bool s_pressed = false, s_dragging = false, s_dragZoom = false, s_dragPan = false;
float s_pressX = 0, s_pressY = 0;
int s_leftClicks = 0, s_rightClicks = 0;
float s_clickFx = 0, s_clickFy = 0;
float s_winW = 0, s_winH = 0;
// what the render thread saw (s_mu)
V3 s_rayEye, s_rayDir;
bool s_haveRay = false;
std::vector<cam::Mark> s_marks;

// ---- input layer (event thread) ----
aurora::input::EventResult onEvent(const aurora::input::InputEvent& e, void*) {
    using aurora::input::EventResult;
    using aurora::input::InputEvent;
    using Kind = aurora::input::InputSource::Kind;
    if (e.source.kind != Kind::Mouse || !s_on) return EventResult::Pass;
    std::lock_guard lk(s_mu);
    if (const auto* w = e.payload.get_if<InputEvent::Scroll>()) {
        s_wheel += std::clamp(-double(w->delta.y), -1.0, 1.0);  // (delta: positive down; up = zoom in)
        return EventResult::Consume;
    }
    const auto* p = e.payload.get_if<InputEvent::PointerChanged>();
    if (!p) return EventResult::Consume;
    using Phase = InputEvent::PointerChanged::Phase;
    if (SDL_Window* win = SDL_GetMouseFocus()) {
        int w = 0, h = 0;
        SDL_GetWindowSize(win, &w, &h);
        if (w > 0) s_winW = float(w);
        if (h > 0) s_winH = float(h);
    }
    if (p->phase == Phase::Down) {
        if (!s_pressed) {
            s_pressed = true;
            s_dragging = false;
            s_dragZoom = (p->modifiers & SDL_KMOD_CTRL) != 0;
            // Shift + drag (2026-12-16: Shift + middle mouse, Blender style) moves the camera off the orbit:
            // the pivot slides along the screen, so parts the orbit kept hidden can be reached
            s_dragPan = !s_dragZoom && (p->modifiers & SDL_KMOD_SHIFT) != 0;
            s_pressX = p->position.x, s_pressY = p->position.y;
        }
        return EventResult::Consume;
    }
    if (p->phase == Phase::Move) {
        if (s_pressed) {
            if (!s_dragging && (std::fabs(p->position.x - s_pressX) > kClickSlop || std::fabs(p->position.y - s_pressY) > kClickSlop))
                s_dragging = true, s_dragFlag = true;
            if (s_dragging) {
                if (s_dragZoom) s_zoomDrag += p->delta.y;
                else if (s_dragPan) s_panDx += p->delta.x, s_panDy += p->delta.y;
                else s_dragDx += p->delta.x, s_dragDy += p->delta.y;
            }
        }
        return EventResult::Consume;
    }
    if (p->phase == Phase::Up || p->phase == Phase::Cancel) {
        if (s_pressed && !s_dragging && p->phase == Phase::Up) {
            if (p->button == SDL_BUTTON_LEFT) s_leftClicks++;
            else if (p->button == SDL_BUTTON_RIGHT) s_rightClicks++;
            s_clickFx = s_winW > 0 ? p->position.x / s_winW : 0.f;
            s_clickFy = s_winH > 0 ? p->position.y / s_winH : 0.f;
        }
        s_pressed = false, s_dragging = false, s_dragFlag = false, s_dragPan = false;
    }
    return EventResult::Consume;
}
bool captures(const aurora::input::InputSource& src, void*) {
    return s_on && src.kind == aurora::input::InputSource::Kind::Mouse;
}
aurora::input::PointerMode pointer(void*) {
    using aurora::input::PointerMode;
    if (!s_on) return PointerMode::None;
    return s_dragFlag ? PointerMode::Relative : PointerMode::Visible;
}

// ---- the bay's level ----
bool isBay(const std::string& id) { return id.rfind(kPrefix, 0) == 0; }

// level.json "bay": {"spot": [x, y, z], "floor": y, "ceiling": y, "camera": {"yaw", "pitch", "dist", "min", "max"}}
// (s_mu held). The room is a drawn copy with no collision: floor and ceiling keep the camera inside it
void readBay(const std::string& id) {
    s_haveSpot = s_haveFloor = s_haveCeiling = false;
    s_want = Orbit{};
    const std::string thumb = level::thumbnailPath(id);
    if (thumb.empty()) return;
    const fs::path dir = fs::path(std::u8string(thumb.begin(), thumb.end())).parent_path();
    std::ifstream f(dir / "level.json", std::ios::binary);
    if (!f) return;
    std::ostringstream ss;
    ss << f.rdbuf();
    const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("bay") || !j["bay"].is_object()) {
        logf("hangarbay", "%s: no \"bay\" in its level.json", id.c_str());
        return;
    }
    const nlohmann::json& b = j["bay"];
    if (b.contains("spot") && b["spot"].is_array() && b["spot"].size() == 3 && b["spot"][0].is_number() &&
        b["spot"][1].is_number() && b["spot"][2].is_number()) {
        s_spot = {b["spot"][0].get<double>(), b["spot"][1].get<double>(), b["spot"][2].get<double>()};
        s_haveSpot = true;
    }
    s_want.pivot = s_spot;
    if (b.contains("floor") && b["floor"].is_number()) {
        s_floor = b["floor"].get<double>(), s_haveFloor = true;
        s_want.lo = s_floor + kRoomGap;
    }
    if (b.contains("ceiling") && b["ceiling"].is_number()) {
        s_ceiling = b["ceiling"].get<double>(), s_haveCeiling = true;
        s_want.hi = s_ceiling - kRoomGap;
    }
    if (b.contains("camera") && b["camera"].is_object()) {
        const nlohmann::json& c = b["camera"];
        if (c.contains("yaw") && c["yaw"].is_number()) s_want.yaw = c["yaw"].get<double>();
        if (c.contains("pitch") && c["pitch"].is_number()) s_want.pitch = c["pitch"].get<double>();
        if (c.contains("dist") && c["dist"].is_number()) s_want.dist = c["dist"].get<double>();
        if (c.contains("min") && c["min"].is_number()) s_want.minDist = std::max(0.1, c["min"].get<double>());
        if (c.contains("max") && c["max"].is_number()) s_want.maxDist = std::max(s_want.minDist, c["max"].get<double>());
    }
}

// the running bay's "bay" numbers read once per visit (s_mu held); a mod's camera set before frame took the camera stays
void ensureBay(const std::string& id) {
    if (s_bayId == id) return;
    s_bayId = id;
    readBay(id);
    s_snap = true;
}

void start(const std::string& id) {
    {
        std::lock_guard lk(s_mu);
        ensureBay(id);
        s_marks.clear();
        s_haveRay = false;
        s_pressed = s_dragging = false;
        s_dragDx = s_dragDy = s_wheel = s_zoomDrag = s_panDx = s_panDy = 0;
    }
    s_id = id;
    camrig::take(kRig);
    s_on = true;
    logf("hangarbay", "%s open: spot %.1f %.1f %.1f", id.c_str(), s_spot.x, s_spot.y, s_spot.z);
}
void stop() {
    s_on = false;
    s_dragFlag = false;
    camrig::release(kRig);
    {
        std::lock_guard lk(s_mu);
        s_marks.clear();
        s_haveRay = false;
        s_bayId.clear();
    }
    logf("hangarbay", "%s closed", s_id.c_str());
    s_id.clear();
}

// the eye: dist back from the pivot, moved in along the same line when that would leave the room's floor or ceiling
V3 eyeOf(const Orbit& o) {
    const V3 f = forward(o.yaw, o.pitch);
    double d = o.dist;
    if (!o.free && f.y < -1e-6 && o.pivot.y < o.hi) d = std::min(d, (o.hi - o.pivot.y) / -f.y);  // (looking down: eye above)
    if (!o.free && f.y > 1e-6 && o.pivot.y > o.lo) d = std::min(d, (o.pivot.y - o.lo) / f.y);    // (looking up: eye below)
    return o.pivot - f * std::max(d, 0.5);
}

}  // namespace

void init() {
    (void)aurora::input::register_layer({
        .label = "red_two.hangar_bay",
        .priority = aurora::input::kGameLayerPriority + 13,  // (over the free camera's +12, under mod windows' +20)
        .onEvent = onEvent,
        .capturesSource = captures,
        .pointerMode = pointer,
    });
}

void frame(Ctx&, double real) {
    const std::string id = level::currentId();
    const bool want = isBay(id) && camrig::available();  // (a bay level runs and has its camera object)
    if (want && (!s_on || id != s_id)) {
        if (s_on) stop();
        start(id);
    } else if (!want && s_on) {
        stop();
    }
    if (!s_on) return;
    Orbit shown;
    {
        std::lock_guard lk(s_mu);
        // the input since the last frame
        s_want.yaw += s_dragDx * kSpin;
        s_want.pitch = std::clamp(s_want.pitch - s_dragDy * kSpin, -kMaxPitch, kMaxPitch);
        const double zoom = std::pow(0.9, s_wheel) * std::pow(1.01, s_zoomDrag);
        s_want.dist = std::clamp(s_want.dist * zoom, s_want.minDist, s_want.maxDist);
        // Shift + drag: the pivot follows the mouse along the screen (one pixel = what a pixel covers at the pivot).
        // 2026-12-17: panning ignores the hangar's walls, floor and ceiling: once panned the eye is free
        // (no pull-in to the room) until the bay opens again or a mod sets the pivot (hangarbay.camera x/y/z)
        if (s_panDx != 0 || s_panDy != 0) {
            const V3 f = forward(s_want.yaw, s_want.pitch);
            const V3 right = norm(cross(f, V3{0, 1, 0}));
            const V3 up = cross(right, f);
            const double perPx = 2.0 * s_want.dist * std::tan(kFov * 0.5 * kDeg) / std::max(1.0, double(s_winH > 0 ? s_winH : 720.f));
            s_want.pivot = s_want.pivot - right * (s_panDx * perPx) + up * (s_panDy * perPx);
            s_want.free = true;
        }
        s_dragDx = s_dragDy = s_wheel = s_zoomDrag = s_panDx = s_panDy = 0;
        // eased: the angles and the distance (in log) glide towards what is wanted
        if (s_snap || s_smooth <= 0.0) {
            s_shown = s_want;
            s_snap = false;
        } else {
            const double k = 1.0 - std::exp(-std::max(real, 0.0) * 3.0 / s_smooth);
            double dy = std::fmod(s_want.yaw - s_shown.yaw, 360.0);
            if (dy > 180) dy -= 360;
            if (dy < -180) dy += 360;
            s_shown.yaw += dy * k;
            s_shown.pitch += (s_want.pitch - s_shown.pitch) * k;
            s_shown.dist = std::exp(std::log(s_shown.dist) + (std::log(s_want.dist) - std::log(s_shown.dist)) * k);
            s_shown.pivot = s_shown.pivot + (s_want.pivot - s_shown.pivot) * k;
            s_shown.minDist = s_want.minDist, s_shown.maxDist = s_want.maxDist;
            s_shown.lo = s_want.lo, s_shown.hi = s_want.hi, s_shown.free = s_want.free;
        }
        shown = s_shown;
    }
    const V3 eye = eyeOf(shown);
    camrig::setPose(kRig, camrig::fromAngles(eye.x, eye.y, eye.z, shown.yaw, shown.pitch, kFov));
}

void draw(ImDrawList*, float ui) {
    if (!s_on) return;
    Orbit shown;
    std::vector<cam::Mark> marks;
    float winW, winH;
    {
        std::lock_guard lk(s_mu);
        shown = s_shown;
        marks = s_marks;
        winW = s_winW, winH = s_winH;
    }
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    const double th = std::tan(kFov * 0.5 * kDeg), aspect = size.y > 0 ? double(size.x) / size.y : 16.0 / 9.0;
    const V3 fwd = forward(shown.yaw, shown.pitch), back = fwd * -1.0;
    const V3 right = norm(cross({0, 1, 0}, back)), up = cross(back, right);
    const V3 eye = eyeOf(shown);
    // the pointer's ray (from SDL: the window's own pixels, as fractions)
    {
        float px = 0, py = 0;
        SDL_GetMouseState(&px, &py);
        if (winW <= 0 || winH <= 0)
            if (SDL_Window* win = SDL_GetMouseFocus()) {
                int w = 0, h = 0;
                SDL_GetWindowSize(win, &w, &h);
                winW = float(w), winH = float(h);
            }
        if (winW > 0 && winH > 0) {
            const double nx = double(px / winW) * 2.0 - 1.0, ny = 1.0 - double(py / winH) * 2.0;
            const V3 dir = norm(fwd + right * (nx * th * aspect) + up * (ny * th));
            std::lock_guard lk(s_mu);
            s_rayEye = eye, s_rayDir = dir, s_haveRay = true;
        }
    }
    // Lua's marks (camera.marks): under the GUIs, as the free camera draws them
    ImDrawList* world = ImGui::GetBackgroundDrawList();
    auto scr = [&](V3 p) {
        const V3 d = p - eye;
        const double z = std::max(1e-3, dot(d, fwd));
        return ImVec2(float(size.x * 0.5 + dot(d, right) / (z * th * aspect) * size.x * 0.5),
                      float(size.y * 0.5 - dot(d, up) / (z * th) * size.y * 0.5));
    };
    constexpr double kNear = 0.1;
    for (const cam::Mark& m : marks) {
        V3 p0{m.a[0], m.a[1], m.a[2]};
        const float w = std::clamp(m.size, 0.2f, 20.f) * ui;
        if (m.line) {
            V3 p1{m.b[0], m.b[1], m.b[2]};
            const double z0 = dot(p0 - eye, fwd), z1 = dot(p1 - eye, fwd);
            if (z0 < kNear && z1 < kNear) continue;
            if (z0 < kNear) p0 = p0 + (p1 - p0) * ((kNear - z0) / (z1 - z0));
            else if (z1 < kNear) p1 = p0 + (p1 - p0) * ((kNear - z0) / (z1 - z0));
            world->AddLine(scr(p0), scr(p1), m.color, w);
            continue;
        }
        if (dot(p0 - eye, fwd) < kNear) continue;
        const ImVec2 sp = scr(p0);
        if (sp.x < -200 || sp.x > size.x + 200 || sp.y < -200 || sp.y > size.y + 200) continue;
        world->AddCircleFilled(sp, w * 4.f, m.color);
        world->AddCircle(sp, w * 4.f + 1.5f * ui, IM_COL32(0, 0, 0, 160), 0, 1.5f * ui);
        if (!m.text.empty()) world->AddText(ImVec2(sp.x + w * 4.f + 6.f * ui, sp.y - 7.f * ui), m.color, m.text.c_str());
    }
}

bool active() { return s_on; }
bool pointerBusy() { return s_on && s_dragFlag; }
bool pointerRay(double eye[3], double dir[3]) {
    if (!s_on) return false;
    std::lock_guard lk(s_mu);
    if (!s_haveRay) return false;
    eye[0] = s_rayEye.x, eye[1] = s_rayEye.y, eye[2] = s_rayEye.z;
    dir[0] = s_rayDir.x, dir[1] = s_rayDir.y, dir[2] = s_rayDir.z;
    return true;
}
void setMarks(std::vector<cam::Mark> marks) {
    std::lock_guard lk(s_mu);
    s_marks = std::move(marks);
}

namespace {
// for Lua
std::string open(const std::string& bay) {
    if (bay.empty() || bay.find_first_of("/\\.") != std::string::npos) return "no such bay: " + bay;
    return level::load(kPrefix + bay);
}
}  // namespace

}  // namespace rt::hangarbay

namespace rt::lua::hangarbay {
namespace hb = ::rt::hangarbay;

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("hangarbay");
    // hangarbay.open([bay]) -> true, or false, why: opens a bay ("mon_cal", the default) from the menus
    t["open"] = [](sol::optional<std::string> bay) -> std::tuple<bool, sol::object> {
        const std::string why = hb::open(bay.value_or("mon_cal"));
        if (why.empty()) return {true, sol::make_object(state(), sol::lua_nil)};
        return {false, sol::make_object(state(), why)};
    };
    // hangarbay.close() -> true, or false, why: back to the page it was opened from (as the pause menu's QUIT)
    t["close"] = []() -> std::tuple<bool, sol::object> {
        if (!hb::active()) return {false, sol::make_object(state(), "no bay is open")};
        const std::string why = ::rt::level::exitLevel();
        if (why.empty()) return {true, sol::make_object(state(), sol::lua_nil)};
        return {false, sol::make_object(state(), why)};
    };
    t["is_open"] = []() { return hb::active(); };
    // (info / camera work from the bay's level_start on: Lua hears it before the bay takes the camera that frame)
    static auto bayNow = []() -> std::string {
        const std::string id = ::rt::level::currentId();
        return hb::isBay(id) ? id : std::string();
    };
    // hangarbay.info() -> {bay, spot = {x, y, z}, floor, ceiling} or nil: the open bay, where a ship stands in it
    // and the heights of the room's floor and ceiling (its level.json "bay")
    t["info"] = [](sol::this_state ts) -> sol::object {
        const std::string id = bayNow();
        if (id.empty()) return sol::make_object(state(), sol::lua_nil);
        sol::state_view lv(ts);
        sol::table r = lv.create_table();
        std::lock_guard lk(hb::s_mu);
        hb::ensureBay(id);
        r["bay"] = id.substr(std::string(hb::kPrefix).size());
        if (hb::s_haveSpot) r["spot"] = lv.create_table_with("x", hb::s_spot.x, "y", hb::s_spot.y, "z", hb::s_spot.z);
        if (hb::s_haveFloor) r["floor"] = hb::s_floor;
        if (hb::s_haveCeiling) r["ceiling"] = hb::s_ceiling;
        return r;
    };
    // hangarbay.camera() -> {x, y, z, dist, min, max, yaw, pitch, smooth}: the orbit wanted now;
    // hangarbay.camera(t): changes the fields given (x, y, z the point it circles; smooth seconds; snap = true jumps)
    t["camera"] = [](sol::this_state ts, sol::optional<sol::table> in) -> sol::object {
        sol::state_view lv(ts);
        std::lock_guard lk(hb::s_mu);
        if (const std::string id = bayNow(); !id.empty()) hb::ensureBay(id);
        if (in) {
            const sol::table& c = *in;
            hb::Orbit& o = hb::s_want;
            o.pivot.x = c.get_or("x", o.pivot.x), o.pivot.y = c.get_or("y", o.pivot.y), o.pivot.z = c.get_or("z", o.pivot.z);
            if (c.get<sol::optional<double>>("x") || c.get<sol::optional<double>>("y") || c.get<sol::optional<double>>("z")) o.free = false;  // (a mod's pivot: back inside the room)
            o.minDist = std::max(0.1, c.get_or("min", o.minDist));
            o.maxDist = std::max(o.minDist, c.get_or("max", o.maxDist));
            o.dist = std::clamp(c.get_or("dist", o.dist), o.minDist, o.maxDist);
            o.yaw = c.get_or("yaw", o.yaw);
            o.pitch = std::clamp(c.get_or("pitch", o.pitch), -hb::kMaxPitch, hb::kMaxPitch);
            hb::s_smooth = std::clamp(c.get_or("smooth", hb::s_smooth), 0.0, 5.0);
            if (c.get_or("snap", false)) hb::s_snap = true;
            return sol::make_object(state(), sol::lua_nil);
        }
        const hb::Orbit& o = hb::s_want;
        sol::table r = lv.create_table();
        r["x"] = o.pivot.x, r["y"] = o.pivot.y, r["z"] = o.pivot.z;
        r["dist"] = o.dist, r["min"] = o.minDist, r["max"] = o.maxDist, r["yaw"] = o.yaw, r["pitch"] = o.pitch;
        r["smooth"] = hb::s_smooth;
        return r;
    };
    // hangarbay.clicks() -> {left, right, x, y}: clicks in the bay so far (not drags, not on a mod window), where the
    // last one was (fractions of the window)
    t["clicks"] = [](sol::this_state ts) {
        sol::table r = sol::state_view(ts).create_table();
        std::lock_guard lk(hb::s_mu);
        r["left"] = hb::s_leftClicks, r["right"] = hb::s_rightClicks, r["x"] = hb::s_clickFx, r["y"] = hb::s_clickFy;
        return r;
    };
}

}  // namespace rt::lua::hangarbay
