// Lua: the camera API and the free camera (camera_api.h, free_cam.h). Positions are game world units (y is up), angles degrees.
//
//   camera.editor()            -> true while the free camera is on (Ctrl+E)
//   camera.editor(on)          turns it on / off (it takes over once a mission's flight camera is found)
//   camera.set_toggle_key([on])    -> the toggle key (Ctrl+E) may turn it on (mods\freecam; off after a mod reload)
//   camera.view()              -> {x, y, z, yaw, pitch, fov} where the free camera is (fov 0 = the game's)
//   camera.set_grid([on [, height]]) -> on, height: the height grid (G moves, drags and new objects keep to it); grid_point() -> {x, y, z} under the pointer on it
//   camera.set_view(t)         moves it there
//   camera.shots()             -> list of scene cameras, each {x, y, z, yaw, pitch, fov}
//   camera.add_shot(t)         -> its number
//   camera.set_shot(n, t)      -> true, or false (no such camera)
//   camera.remove_shot(n)      -> true / false
//   camera.active_shot()       -> number (0: none); camera.active_shot(n) picks one
//   camera.look_through([on])  -> true while looking through the active one; on / off with an argument
//   camera.free_cam()          -> true while flying (F, WASD) is on
//   camera.set_smoothing([secs])   -> seconds the camera eases after input (0 to 5)
//   camera.set_pause_world(on)     Space's pause (only while the free camera is on)
//   camera.set_freeze_player([on])  the player parked while the free camera is on (frozen, no damage; default on)
//   camera.set_hide_player([on])    and not drawn (default off)
//   camera.get_selected() / camera.set_selected(addr|nil)   the object picked (its address; the level editor picks on click), nil none
//   camera.clicks()            -> {left, right, x, y}: left / right clicks in the world so far, where the last right one was
//   camera.marks(list|nil)     dots and lines drawn in the world while the free camera is on (or a hangar bay is open)
//   camera.locked() / camera.lock(addr|nil)       the camera locked behind an object
//   camera.top_view()          the whole map from above;  camera.map_center()  back to the map's middle
//   camera.frame(addr|nil)     fit an object in view (nil: the player's craft)
//   camera.map_bounds()        -> {x, y, z, half, top}: the map's middle, half its size, its high objects' y
//   camera.orbit(t|nil)        orbit mode: circle t = {x, y, z, dist, min, max, yaw, pitch, smooth}, every drag turns, the wheel zooms
//   camera.floor(x, y, z)      -> y of what stands under the point, or nil, "waiting" / "nothing below"
//   camera.pick_at(x, y) / camera.picked()   the object a click at (x, y) would pick (next frame)
//   camera.pointer_ray()       -> {x, y, z, dx, dy, dz}: the eye and the pointer's direction, or nil
//   camera.get_hovered()       -> the object the level editor's pointer is over (as get_selected), or nil
//   camera.set_hover_boxes(list|nil)  objects drawn with the pointer's hover box (a carried card's targets)
//
// The camera rig (camera_rig.h, 2026-12-01): a mod takes the game's camera itself, no player craft needed.
//   camera.free([t])           takes the camera (if not yet) and puts it at t = {x, y, z, yaw, pitch, fov}
//                              (missing fields: where it is now). The game's own camera changes wait meanwhile.
//   camera.release()           gives it back (the game's view blends in; camera.release_blend secs, default 0.5)
//   camera.owner()             -> "game", "editor" or "lua" (who shows the camera now)
//   camera.get()               -> {x, y, z, yaw, pitch, fov} of the camera as drawn now (nil outside a mission)
//   camera.held_kind()         -> the view kind the game asked for while it was taken (nil: none)
// The lens (2026-12-14): a zoom and a hand-held sway over whatever view the rig shows (camera.free, the editor
// camera, a custom cutscene), on real time. The game's own views (the player's chase camera) are not changed.
//   camera.zoom(fov [, secs = 1 [, ease = true]])     zoom to fov (vertical degrees, 1 - 120) over secs
//   camera.zoom_fit(object [, share = 0.4 [, secs = 1 [, ease]]])  zoom so the object (handle / address) fills share
//                              (0.05 - 1) of the screen's height, kept framed as it moves -> true, or false and why
//   camera.zoom_reset([secs = 1 [, ease]])          back to the view's own fov (the lens lets go there)
//   camera.handheld(amount [, secs = 0.5])          movie camera sway: 0 off, 1 a steady hand, up to 3
//   camera.lens()              -> {fov (nil: no zoom), handheld}
//   camera.fov_kick(fov [, secs = 1])  (2026-12-15) whatever view is shown, the player's chase and cockpit views too,
//                              jumps to fov (vertical degrees, 20 - 150) and eases back to its own over secs (eased
//                              in and out: the hyperspace exit's wide-angle punch). fov 0: off at once
#include "lua_camera.h"
#include "lua_core.h"

#include "camera_rig.h"
#include "camera_api.h"
#include "free_cam.h"
#include "hangar_bay.h"
#include "mod_ui.h"
#include "world_spawn.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <tuple>
#include <vector>

namespace rt::lua::camera {
namespace {
cam::Pose poseFrom(const sol::table& t, const cam::Pose& base) {
    cam::Pose p = base;
    p.pos[0] = t.get_or("x", p.pos[0]);
    p.pos[1] = t.get_or("y", p.pos[1]);
    p.pos[2] = t.get_or("z", p.pos[2]);
    p.yaw = t.get_or("yaw", p.yaw);
    p.pitch = t.get_or("pitch", p.pitch);
    p.fov = t.get_or("fov", p.fov);
    return p;
}
sol::table toTable(sol::state_view lua, const cam::Pose& p) {
    sol::table t = lua.create_table();
    t["x"] = p.pos[0];
    t["y"] = p.pos[1];
    t["z"] = p.pos[2];
    t["yaw"] = p.yaw;
    t["pitch"] = p.pitch;
    t["fov"] = p.fov;
    return t;
}
constexpr const char* kLuaRig = "lua";
sol::table rigTable(sol::state_view lua, const camrig::Pose& p) {
    double x, y, z, yaw, pitch;
    camrig::toAngles(p, x, y, z, yaw, pitch);
    sol::table t = lua.create_table();
    t["x"] = x, t["y"] = y, t["z"] = z, t["yaw"] = yaw, t["pitch"] = pitch;
    t["fov"] = p.fov > 0.5 ? p.fov : camrig::gameFov();
    return t;
}
}  // namespace

void bind(sol::state& lua) {
    sol::table cam = lua.create_named_table("camera");
    cam["editor"] = sol::overload([] { return cam::enabled(); },
                                  [](bool on) {
                                      cam::setEnabled(on);
                                      return on;
                                  });
    ::rt::lua::getSet(cam, "toggle_key", sol::overload([] { return cam::toggleKey(); },
                                      [](bool on) {
                                          cam::setToggleKey(on);
                                          return on;
                                      }));
    cam["view"] = [](sol::this_state ts) { return toTable(sol::state_view(ts), cam::view()); };
    // camera.get_grid() -> on, height; camera.set_grid(true [, height]) (no height: the camera's own) / camera.set_grid(false)
    ::rt::lua::getSet(cam, "grid", sol::overload(
        []() {
            double y = 0;
            const bool on = cam::grid(y);
            return std::make_tuple(on, y);
        },
        [](bool on, sol::optional<double> y) {
            cam::setGrid(on, y ? *y : std::nan(""));
            double h = 0;
            const bool now = cam::grid(h);
            return std::make_tuple(now, h);
        }));
    // camera.grid_point() -> {x, y, z} where the mouse pointer meets the height grid, or nil
    cam["grid_point"] = [](sol::this_state ts) -> sol::object {
        double p[3];
        if (!cam::gridPoint(p)) return sol::make_object(ts, sol::lua_nil);
        sol::table t = sol::state_view(ts).create_table();
        t["x"] = p[0], t["y"] = p[1], t["z"] = p[2];
        return t;
    };
    // camera.clicks() -> {left, right, x, y}: how many left / right clicks the free camera has had in the world (they
    // only go up) and where the last right click was (fractions of the display, 0..1). A right click picks the object
    // under it first, as a left click does (camera.get_selected), or a flight group's diamond (group.get_selected).
    // 2026-12-09: the level editor's right-click object menu
    cam["clicks"] = [](sol::this_state ts) {
        int l = 0, r = 0;
        float x = 0, y = 0;
        cam::clicks(l, r, x, y);
        sol::table t = sol::state_view(ts).create_table();
        t["left"] = l, t["right"] = r, t["x"] = x, t["y"] = y;
        return t;
    };
    // camera.marks(list | nil): dots and lines drawn in the world while the free camera is on or a hangar bay is open
    // (under the GUIs).
    // Each {x, y, z [, x2, y2, z2] [, color] [, size] [, text]}: with x2..z2 a line from x,y,z to there, else a dot
    // (with its text beside it). color "#rrggbb" or {r, g, b [, a]} (0-255), default white; size 1. Replaces the last
    // list; nil or {} clears it. Not saved: the caller draws them again (the Land / take off script's nodes)
    cam["marks"] = [](sol::optional<sol::table> list) {
        std::vector<cam::Mark> out;
        if (list) {
            for (size_t i = 1; i <= list->size() && out.size() < 4096; i++) {
                const sol::object o = (*list)[i];
                if (o.get_type() != sol::type::table) continue;
                const sol::table t = o.as<sol::table>();
                cam::Mark m;
                m.a[0] = t.get_or("x", 0.0), m.a[1] = t.get_or("y", 0.0), m.a[2] = t.get_or("z", 0.0);
                const sol::optional<double> x2 = t["x2"];
                if (x2) {
                    m.line = true;
                    m.b[0] = *x2, m.b[1] = t.get_or("y2", m.a[1]), m.b[2] = t.get_or("z2", m.a[2]);
                }
                if (!std::isfinite(m.a[0]) || !std::isfinite(m.a[1]) || !std::isfinite(m.a[2]) || !std::isfinite(m.b[0]) ||
                    !std::isfinite(m.b[1]) || !std::isfinite(m.b[2]))
                    continue;
                unsigned r = 255, g = 255, b = 255, al = 255;
                const sol::object c = t["color"];
                if (c.get_type() == sol::type::string) {
                    const std::string h = c.as<std::string>();
                    unsigned v = 0;
                    if (std::sscanf(h.c_str(), "#%6x", &v) == 1) r = (v >> 16) & 255, g = (v >> 8) & 255, b = v & 255;
                } else if (c.get_type() == sol::type::table) {
                    const sol::table ct = c.as<sol::table>();
                    r = unsigned(std::clamp(ct.get_or(1, 255.0), 0.0, 255.0)), g = unsigned(std::clamp(ct.get_or(2, 255.0), 0.0, 255.0));
                    b = unsigned(std::clamp(ct.get_or(3, 255.0), 0.0, 255.0)), al = unsigned(std::clamp(ct.get_or(4, 255.0), 0.0, 255.0));
                }
                m.color = (al << 24) | (b << 16) | (g << 8) | r;  // (IM_COL32's packing)
                m.size = float(t.get_or("size", 1.0));
                m.text = t.get_or("text", std::string());
                if (m.text.size() > 64) m.text.resize(64);
                // card = "destroy" ...: an objective card picture standing on the point instead of the dot (2026-12-19)
                m.card = t.get_or("card", std::string());
                m.caption = t.get_or("caption", std::string());
                if (m.card.size() > 16) m.card.resize(16);
                if (m.caption.size() > 12) m.caption.resize(12);
                // ring = radius: a flat circle on the point's height instead of the dot (2026-12-19: Shift + a card)
                m.ring = std::clamp(t.get_or("ring", 0.0), 0.0, 100000.0);
                if (!std::isfinite(m.ring)) m.ring = 0;
                // slot / slots: cards side by side over one point; key: hover + click (camera.mark_hover / mark_clicked)
                m.slots = std::clamp(t.get_or("slots", 1), 1, 16);
                m.slot = std::clamp(t.get_or("slot", 0), 0, m.slots - 1);
                m.key = t.get_or("key", std::string());
                if (m.key.size() > 64) m.key.resize(64);
                // (2026-12-24) a card's own picture, its place on the screen, dots, a note under the pointer, the wheel
                if (const std::string image = t.get_or("image", std::string()); !image.empty()) {
                    m.image = ::rt::modui::imagePath(image);
                    if (m.card.empty()) m.card = "blank";
                }
                m.dx = float(std::clamp(t.get_or("dx", 0.0), -2000.0, 2000.0)), m.dy = float(std::clamp(t.get_or("dy", 0.0), -2000.0, 2000.0));
                m.stem = t.get_or("stem", true);
                m.dots = std::clamp(t.get_or("dots", 0), 0, 12);
                m.hint = t.get_or("hint", std::string());
                if (m.hint.size() > 200) m.hint.resize(200);
                m.wheel = t.get_or("wheel", false);
                m.dotted = t.get_or("dotted", false), m.pulse = t.get_or("pulse", false);
                out.push_back(std::move(m));
            }
        }
        ::rt::hangarbay::setMarks(out);  // (a hangar bay draws them too: the Ship Editor's nodes)
        cam::setMarks(std::move(out));
    };
    cam["set_view"] = [](const sol::table& t) { cam::setView(poseFrom(t, cam::view())); };
    cam["shots"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        sol::table list = lv.create_table();
        int i = 1;
        for (const cam::Pose& p : cam::shots()) list[i++] = toTable(lv, p);
        return list;
    };
    cam["add_shot"] = [](const sol::table& t) { return cam::addShot(poseFrom(t, cam::view())); };
    cam["set_shot"] = [](int n, const sol::table& t) {
        const std::vector<cam::Pose> all = cam::shots();
        if (n < 1 || n > int(all.size())) return false;
        return cam::setShot(n, poseFrom(t, all[size_t(n - 1)]));
    };
    cam["remove_shot"] = [](int n) { return cam::removeShot(n); };
    cam["active_shot"] = sol::overload([] { return cam::activeShot(); },
                                       [](int n) { return cam::setActiveShot(n) ? n : cam::activeShot(); });
    cam["look_through"] = sol::overload([] { return cam::lookingThrough(); },
                                        [](bool on) {
                                            cam::lookThrough(on);
                                            return cam::lookingThrough();
                                        });
    cam["free_cam"] = [] { return freecam::walking(); };
    ::rt::lua::getSet(cam, "smoothing", sol::overload([] { return cam::smoothing(); },
                                     [](double s) {
                                         cam::setSmoothing(s);
                                         return cam::smoothing();
                                     }));
    ::rt::lua::getSet(cam, "game_keys", sol::overload([] { return cam::gameKeys(); }, [](bool on) { cam::setGameKeys(on); }));
    cam["set_pause_world"] = [](bool on) { cam::setWorldPaused(on); };
    // the parked player while the free camera is on (camera_api.h): frozen + no damage, hidden
    ::rt::lua::getSet(cam, "freeze_player", sol::overload([] { return cam::freezePlayer(); }, [](bool on) { cam::setFreezePlayer(on); }));
    ::rt::lua::getSet(cam, "hide_player", sol::overload([] { return cam::hidePlayer(); }, [](bool on) { cam::setHidePlayer(on); }));
    // objects: their addresses (as the debug overlay shows them), nil = none
    cam["get_selected"] = []() -> sol::optional<u32> { const u32 o = cam::selected(); return o ? sol::optional<u32>(o) : sol::nullopt; };
    cam["set_selected"] = [](sol::optional<u32> o) { cam::select(o.value_or(0)); };
    cam["locked"] = []() -> sol::optional<u32> { const u32 o = cam::lockedObject(); return o ? sol::optional<u32>(o) : sol::nullopt; };
    cam["lock"] = [](sol::optional<u32> o) { cam::lockObject(o.value_or(0)); };
    // views (the next frame, while the free camera is on)
    cam["top_view"] = [] { cam::topView(); };
    cam["map_center"] = [] { cam::mapCenter(); };
    cam["frame"] = [](sol::optional<u32> o) { cam::frame(o.value_or(0)); };
    // orbit mode (the Ship Editor): nil / false lets go
    cam["orbit"] = [](sol::object t) {
        cam::Orbit o;
        if (t.get_type() != sol::type::table) {
            o.on = false;
            cam::orbit(o);
            return;
        }
        const sol::table tt = t.as<sol::table>();
        auto num = [&](const char* k, double def) {
            const sol::optional<double> v = tt[k];
            return v && std::isfinite(*v) ? *v : def;
        };
        o.pos[0] = num("x", 0.0), o.pos[1] = num("y", 0.0), o.pos[2] = num("z", 0.0);
        o.dist = num("dist", NAN), o.minDist = num("min", NAN), o.maxDist = num("max", NAN);
        o.yaw = num("yaw", NAN), o.pitch = num("pitch", NAN), o.smooth = num("smooth", NAN);
        cam::orbit(o);
    };
    cam["orbiting"] = [] { return cam::orbiting(); };
    // camera.mark_hover() -> the key of the card mark under the pointer, or nil; camera.mark_clicked() -> the key of a
    // card mark left-clicked since the last call (once), or nil. The click goes to Lua only: the level editor's pick and
    // box select don't see it. 2026-12-19: objective / event cards clicked in the world
    cam["mark_hover"] = [](sol::this_state ts) -> sol::object {
        const std::string k = cam::markHover();
        if (k.empty()) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, k);
    };
    // (2026-12-20) a second value: "left" or "right" (a right click on a card: Lua's too, no right-click menu)
    cam["mark_clicked"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        bool right = false;
        const std::string k = cam::takeMarkClick(&right);
        if (k.empty()) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, sol::lua_nil)};
        return {sol::make_object(ts, k), sol::make_object(ts, std::string(right ? "right" : "left"))};
    };
    // camera.mark_held() (2026-12-23) -> the key of the card mark the left button went down on, until it is let go, else nil:
    // a card dragged in the world (its owner moves it with camera.pointer_ray and draws its marks again)
    cam["mark_held"] = [](sol::this_state ts) -> sol::object {
        const std::string k = cam::markHeld();
        if (k.empty()) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, k);
    };
    // camera.mark_wheel() (2026-12-24) -> the key of the card mark (one with wheel = true) the mouse wheel was turned over
    // and the notches since the last call (+ up), else nil. The camera doesn't zoom then
    cam["mark_wheel"] = [](sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        std::string k;
        const int n = cam::takeMarkWheel(k);
        if (n == 0) return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, sol::lua_nil)};
        return {sol::make_object(ts, k), sol::make_object(ts, n)};
    };
    // camera.pick_at(x, y): asks what object the level editor's click would pick at (x, y) (fractions of the screen,
    // ui.pointer's); camera.picked(): nil while waiting (the free camera's next frame), false (nothing there / never
    // asked) or the object's address (as camera.get_selected). 2026-12-19: objective cards dropped on the world
    cam["pick_at"] = [](double x, double y) {
        cam::requestPick(float(std::clamp(x, 0.0, 1.0)), float(std::clamp(y, 0.0, 1.0)));
        return true;
    };
    cam["picked"] = [](sol::this_state ts) -> sol::object {
        u32 obj = 0;
        const int r = cam::pickResult(obj);
        if (r == 0) return sol::lua_nil;
        if (r < 0 || obj == 0) return sol::make_object(ts, false);
        return sol::make_object(ts, obj);
    };
    // camera.get_hovered() -> the placed object the level editor's pointer is over now (its address, as
    // camera.get_selected), or nil. camera.set_hover_boxes({addr, ...} | nil): those objects get the hover box (the
    // amber wireframe the pointer's object gets) until changed. 2026-12-20: objective cards shown on hover, and a card
    // carried over the world boxes what it would go on
    cam["get_hovered"] = []() -> sol::optional<u32> { const u32 o = cam::hoverObj(); return o ? sol::optional<u32>(o) : sol::nullopt; };
    cam["set_hover_boxes"] = [](sol::optional<sol::table> list) {
        std::vector<u32> objs;
        if (list)
            for (size_t i = 1; i <= list->size() && objs.size() < 256; i++)
                if (const sol::optional<u32> o = list->get<sol::optional<u32>>(i); o && *o) objs.push_back(*o);
        cam::setHoverBoxes(std::move(objs));
    };
    // camera.pointer_ray() -> {x, y, z, dx, dy, dz}: the free camera's eye and the mouse pointer's direction (unit
    // length) from it, or nil (the free camera off / not drawn yet). 2026-12-19: a card dragged over the world
    cam["pointer_ray"] = [](sol::this_state ts) -> sol::object {
        double e[3], d[3];
        if (!cam::pointerRay(e, d)) return sol::make_object(ts, sol::lua_nil);
        sol::table t = sol::state_view(ts).create_table();
        t["x"] = e[0], t["y"] = e[1], t["z"] = e[2], t["dx"] = d[0], t["dy"] = d[1], t["dz"] = d[2];
        return t;
    };
    cam["floor"] = [](double x, double y, double z) -> std::tuple<sol::optional<double>, sol::optional<std::string>> {
        double out = 0;
        const int r = cam::floorAt(x, y, z, out);
        if (r > 0) return {out, sol::nullopt};
        return {sol::nullopt, std::string(r == 0 ? "waiting" : "nothing below")};
    };
    // the camera rig (camera_rig.h)
    cam["free"] = [](sol::optional<sol::table> t) {
        camrig::Pose base;
        if (!camrig::pose(kLuaRig, base) && !camrig::currentPose(base)) base = camrig::Pose{};
        if (!camrig::holds(kLuaRig)) camrig::take(kLuaRig);
        if (t) {
            double x, y, z, yaw, pitch;
            camrig::toAngles(base, x, y, z, yaw, pitch);
            const sol::table& v = *t;
            const double fov = v.get_or("fov", base.fov);
            camrig::setPose(kLuaRig, camrig::fromAngles(v.get_or("x", x), v.get_or("y", y), v.get_or("z", z), v.get_or("yaw", yaw),
                                                        v.get_or("pitch", pitch), fov));
        }
        return true;
    };
    cam["release"] = [] { camrig::release(kLuaRig); };
    cam["owner"] = [] {
        const std::string o = camrig::owner();
        return o.empty() || !camrig::active() ? std::string("game") : o;
    };
    cam["get"] = [](sol::this_state ts) -> sol::object {
        camrig::Pose p;
        if (!camrig::currentPose(p)) return sol::nil;
        return rigTable(sol::state_view(ts), p);
    };
    cam["release_blend"] = sol::overload([] { return camrig::releaseBlend(); },
                                         [](double s) {
                                             camrig::setReleaseBlend(s);
                                             return camrig::releaseBlend();
                                         });
    cam["held_kind"] = []() -> sol::optional<int> {
        const int k = camrig::heldKind();
        return k >= 0 ? sol::optional<int>(k) : sol::nullopt;
    };
    // ---- the lens (2026-12-14)
    cam["zoom"] = [](double fov, sol::optional<double> secs, sol::optional<bool> ease) {
        if (!std::isfinite(fov)) return;
        camrig::lensZoom(std::clamp(fov, 1.0, 120.0), secs.value_or(1.0), ease.value_or(true));
    };
    cam["zoom_fit"] = [](double hd, sol::optional<double> share, sol::optional<double> secs,
                         sol::optional<bool> ease) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object"};
        double r = 0.0;
        if (!::rt::worldspawn::modelRadius(obj, r)) r = 7.5;  // (its model's size unknown: framed as if 15 across)
        const double sh = share.value_or(0.4);
        if (!std::isfinite(sh)) return {false, "share is a number (0.05 - 1)"};
        camrig::lensZoomFit(obj, r, sh, secs.value_or(1.0), ease.value_or(true));
        return {true, ""};
    };
    cam["zoom_reset"] = [](sol::optional<double> secs, sol::optional<bool> ease) {
        camrig::lensZoom(0.0, secs.value_or(1.0), ease.value_or(true));
    };
    cam["fov_kick"] = [](double fov, sol::optional<double> secs) {
        if (!std::isfinite(fov)) return;
        camrig::fovKick(fov > 0 ? std::clamp(fov, 20.0, 150.0) : 0.0, std::clamp(secs.value_or(1.0), 0.05, 30.0));
    };
    cam["handheld"] = [](double amount, sol::optional<double> secs) {
        if (!std::isfinite(amount)) return;
        camrig::lensHandheld(amount, secs.value_or(0.5));
    };
    cam["lens"] = [](sol::this_state ts) {
        double fov = 0.0, k = 0.0;
        camrig::lensState(fov, k);
        sol::table t = sol::state_view(ts).create_table();
        if (fov > 0) t["fov"] = fov;
        t["handheld"] = k;
        return t;
    };
    cam["map_bounds"] = [](sol::this_state ts) {
        const cam::MapBounds b = cam::mapBounds();
        sol::table t = sol::state_view(ts).create_table();
        t["x"] = b.center[0];
        t["y"] = b.center[1];
        t["z"] = b.center[2];
        t["half"] = b.half;
        t["top"] = b.top;
        return t;
    };
}

void reset() {
    camrig::lensZoom(0.0, 0.0, false);  // (a mod reload drops the lens: no zoom, no sway)
    camrig::lensHandheld(0.0, 0.0);
    camrig::fovKick(0.0, 0.0);
    camrig::release(kLuaRig);      // (a mod that had the camera takes it again as it loads)
    cam::setToggleKey(false);  // (a mod turns it on again as it loads: mods\freecam)
    cam::setGameKeys(false);   // (the Hangar turns it on while you fly a pinned craft)
}

}  // namespace rt::lua::camera
