// Model nodes from Lua (model_nodes.h).
#include "model_nodes.h"
#include "control.h"
#include "game_funcs.h"
#include "objects.h"
#include "runtime.h"
#include "tunables.h"
#include "world_spawn.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <set>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace rt::modelnodes {
namespace {
struct Hidden {
    u32 obj = 0;
    std::set<int> nodes;
};
std::unordered_map<u32, Hidden> s_hidden;  // by model handle (obj +0xC8); game thread only
struct Saved {
    u32 at;
    u32 v[12];  // (the whole 3x4)
};
std::vector<Saved> s_saved;
constexpr u32 kAxes[9] = {0, 4, 8, 16, 20, 24, 32, 36, 40};  // the 3x3 of a 3x4 row matrix (translation +12 / +28 / +44 kept)
void save(u32 m) {
    Saved sv{m, {}};
    for (u32 k = 0; k < 12; k++) sv.v[k] = pk32(m + 4 * k);
    s_saved.push_back(sv);
}
}  // namespace

void drawBegin(u32 model) {
    s_saved.clear();
    if (const auto it = s_hidden.find(model); it != s_hidden.end()) {
        if (pk32(it->second.obj + 0xC8) != model) {  // (the object is gone: its slot holds something else)
            s_hidden.erase(it);
        } else {
            for (const int n : it->second.nodes) {
                const u32 m = objects::nodePose(it->second.obj, n);
                if (!m) continue;
                save(m);
                for (int k = 0; k < 9; k++) wr32(m + kAxes[k], 0);
            }
        }
    }
}
void drawEnd() {
    for (auto sv = s_saved.rbegin(); sv != s_saved.rend(); ++sv)
        for (u32 k = 0; k < 12; k++) wr32(sv->at + 4 * k, sv->v[k]);
    s_saved.clear();
}
void reset() { s_hidden.clear(); }

// ---- LOOK POINT (model_nodes.h) ---------------------------------------------------------------------------------------
namespace {
struct Body {
    int a, b;  // two nodes whose middle is the body's middle as posed
};
constexpr Body kBWing{14, 16};  // wing tip, cockpit
// nudges on top, in its own axes (engine_scripts\look_point.json, live): blended by its wings, folded (0) .. open (1)
// (folded up 4: set by eye in the editor, 2026-12-20: "working now. I set it to 4.0")
RT_TUNE(kBWingOpenRight, "look_point", "bwing_open_right", 0.f, -40.f, 40.f, 1.f, "B-wing, wings open: look point moved right (units)");
RT_TUNE(kBWingOpenUp, "look_point", "bwing_open_up", 0.f, -40.f, 40.f, 1.f, "B-wing, wings open: look point moved up (units)");
RT_TUNE(kBWingOpenNose, "look_point", "bwing_open_nose", 0.f, -40.f, 40.f, 1.f, "B-wing, wings open: look point moved forward (units)");
RT_TUNE(kBWingFoldedRight, "look_point", "bwing_folded_right", 0.f, -40.f, 40.f, 1.f, "B-wing, wings folded: look point moved right (units)");
RT_TUNE(kBWingFoldedUp, "look_point", "bwing_folded_up", 4.f, -40.f, 40.f, 1.f, "B-wing, wings folded: look point moved up (units)");
RT_TUNE(kBWingFoldedNose, "look_point", "bwing_folded_nose", 0.f, -40.f, 40.f, 1.f, "B-wing, wings folded: look point moved forward (units)");
struct Look {
    u32 obj = 0;
    double off[3] = {0, 0, 0};  // along its unit rows right, up, nose
    int unasked = 0;            // frames since the last ask
};
std::mutex s_lookMu;
std::vector<Look> s_looks;  // (s_lookMu)
const Body* bodyOf(u32 obj) {
    return pk32(obj + 0x80) == GA(0x7FDD2EC0u) ? &kBWing : nullptr;  // (the B-wing)
}
void unitRows(u32 obj, double r[9]) {
    for (u32 k = 0; k < 3; k++) {
        double l = 0;
        for (u32 i = 0; i < 3; i++) r[3 * k + i] = pkf(obj + 0x84 + 12 * k + 4 * i), l += r[3 * k + i] * r[3 * k + i];
        l = std::sqrt(l);
        for (u32 i = 0; i < 3; i++) r[3 * k + i] = l > 1e-6 ? r[3 * k + i] / l : (k == i ? 1.0 : 0.0);
    }
}
}  // namespace
bool lookPoint(u32 obj, double out[3]) {
    if (!guestPtr(obj) || !guestPtr(pk32(obj + 0x80))) return false;
    for (u32 i = 0; i < 3; i++) out[i] = pkf(obj + 0xA8 + 4 * i);
    if (!bodyOf(obj)) return true;
    double off[3] = {0, 0, 0};
    {
        std::lock_guard lk(s_lookMu);
        const auto it = std::find_if(s_looks.begin(), s_looks.end(), [&](const Look& l) { return l.obj == obj; });
        if (it == s_looks.end()) {
            if (s_looks.size() < 64) s_looks.push_back(Look{obj});
            return true;
        }
        it->unasked = 0;
        std::copy(it->off, it->off + 3, off);
    }
    double r[9];
    unitRows(obj, r);
    for (u32 i = 0; i < 3; i++) out[i] += r[i] * off[0] + r[3 + i] * off[1] + r[6 + i] * off[2];
    return true;
}
void lookFrame(Ctx& c) {
    std::vector<u32> objs;
    {
        std::lock_guard lk(s_lookMu);
        std::erase_if(s_looks, [](Look& l) { return ++l.unasked > 120; });
        for (const Look& l : s_looks) objs.push_back(l.obj);
    }
    for (const u32 obj : objs) {
        double off[3] = {0, 0, 0};
        const Body* b = guestPtr(obj) && guestPtr(pk32(obj + 0x80)) && !(pk32(obj) & 2u) ? bodyOf(obj) : nullptr;
        const u32 model = b ? pk32(obj + 0xC8) : 0;
        if (b && model && objects::modelOf(obj) && objects::nodePose(obj, b->a) && objects::nodePose(obj, b->b)) {
            const u32 at = ((c.r[1] - 0x1C0u) & ~0xFu);  // (below the stack pointer)
            double mid[3] = {0, 0, 0};
            bool ok = true;
            for (const int n : {b->a, b->b}) {
                ::rt::control::guestCall(c, gfn::ModelNodeMatrix, at, model, obj + 0x84, u32(n));
                for (u32 i = 0; i < 3; i++) {
                    const double v = pkf(at + 0x24 + 4 * i);
                    ok = ok && std::isfinite(v);
                    mid[i] += 0.5 * v;
                }
            }
            double r[9], d[3];
            unitRows(obj, r);
            for (u32 i = 0; i < 3; i++) d[i] = mid[i] - pkf(obj + 0xA8 + 4 * i);
            for (u32 k = 0; k < 2; k++) off[k] = r[3 * k] * d[0] + r[3 * k + 1] * d[1] + r[3 * k + 2] * d[2];  // (nose: 0)
            if (!ok || !(std::hypot(off[0], off[1]) < 5000.0)) off[0] = off[1] = 0.0;
            const double w = std::clamp(double(pkf(obj + 0x1EC)), 0.0, 1.0);  // (its wings now)
            off[0] += kBWingFoldedRight + (kBWingOpenRight - kBWingFoldedRight) * w;
            off[1] += kBWingFoldedUp + (kBWingOpenUp - kBWingFoldedUp) * w;
            off[2] += kBWingFoldedNose + (kBWingOpenNose - kBWingFoldedNose) * w;
        }
        std::lock_guard lk(s_lookMu);
        for (Look& l : s_looks)
            if (l.obj == obj) std::copy(off, off + 3, l.off);
    }
}
}  // namespace rt::modelnodes

namespace rt::lua::modelnodes {
void bind(sol::state& lua) {
    sol::table world = apiTable(lua.lua_state(), "world");
    // world.get_node_position(h, node) -> x, y, z, or nil and why
    world["get_node_position"] = [](double hd, int node, sol::this_state ts) -> std::tuple<sol::object, sol::object, sol::object> {
        const auto nil = sol::make_object(ts, sol::lua_nil);
        const auto fail = [&](const char* why) { return std::tuple<sol::object, sol::object, sol::object>{nil, sol::make_object(ts, why), nil}; };
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return fail("no such object");
        const u32 model = pk32(obj + 0xC8);  // (a model instance handle, passed as the game passes it)
        if (!model || !::rt::objects::modelOf(obj)) return fail("it has no model");
        if (node < 0 || (node > 0 && !::rt::objects::nodePose(obj, node))) return fail("no such node in its model");
        Ctx& c = ::rt::worldspawn::luaCtx();
        const u32 out = ((c.r[1] - 0x1C0u) & ~0xFu);  // (below the stack pointer)
        ::rt::control::guestCall(c, gfn::ModelNodeMatrix, out, model, obj + 0x84, u32(node));
        const double x = pkf(out + 0x24), y = pkf(out + 0x28), z = pkf(out + 0x2C);
        if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(z)) return fail("no such node in its model");
        return {sol::make_object(ts, x), sol::make_object(ts, y), sol::make_object(ts, z)};
    };
    // world.set_node_hidden(h, node [, on = true]) -> true, or false and why
    world["set_node_hidden"] = [](double hd, int node, sol::optional<bool> on) -> std::tuple<bool, std::string> {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return {false, "no such object"};
        const u32 model = pk32(obj + 0xC8);
        if (!model || !::rt::objects::modelOf(obj)) return {false, "it has no model"};
        if (node < 1 || !::rt::objects::nodePose(obj, node)) return {false, "no such node in its model"};
        auto& hid = ::rt::modelnodes::s_hidden;
        if (on.value_or(true)) {
            auto& e = hid[model];
            e.obj = obj;
            e.nodes.insert(node);
        } else if (const auto it = hid.find(model); it != hid.end()) {
            it->second.nodes.erase(node);
            if (it->second.nodes.empty()) hid.erase(it);
        }
        return {true, ""};
    };
    // world.is_node_hidden(h, node) -> true while hidden
    world["is_node_hidden"] = [](double hd, int node) -> bool {
        const u32 obj = ::rt::worldspawn::anyObject(hd);
        if (!obj) return false;
        const auto it = ::rt::modelnodes::s_hidden.find(pk32(obj + 0xC8));
        return it != ::rt::modelnodes::s_hidden.end() && it->second.obj == obj && it->second.nodes.count(node);
    };
}
}  // namespace rt::lua::modelnodes
