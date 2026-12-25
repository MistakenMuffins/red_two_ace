// Model looks: see model_look.h.
#include "model_look.h"

#include "runtime.h"
#include "world_spawn.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <string>
#include <tuple>
#include <vector>

namespace rt::looks {
namespace {

constexpr u32 kVtAt = 0x80, kPlaceAt = 0xA8, kModelAt = 0xC8;
constexpr double kSamePos = 2.0;  // a draw whose matrix stands this close to the object's place is its (ship_nodes.cpp)


struct Entry {
    u32 obj = 0, vt = 0;  // (the vtable it had: an object made later at the same address isn't it)
    Look look;
};
std::vector<Entry> s_looks;

double now() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// a smooth shimmer 0..1 (two sines and a fast jitter, so it doesn't look like a pulse)
float shimmer(double t, u32 seed) {
    const double s = double(seed % 97) * 0.37;
    const double v = 0.5 + 0.25 * std::sin(t * 7.3 + s) + 0.15 * std::sin(t * 23.1 + s * 2.0) +
                     0.1 * std::sin(t * 61.7 + s * 3.0);
    return float(std::clamp(v, 0.0, 1.0));
}

}  // namespace

void set(u32 obj, const Look& look) {
    if (!guestPtr(obj)) return;
    const u32 vt = pk32(obj + kVtAt);
    for (Entry& e : s_looks)
        if (e.obj == obj) {
            e.vt = vt, e.look = look;
            return;
        }
    s_looks.push_back({obj, vt, look});
}

void clear(u32 obj) {
    s_looks.erase(std::remove_if(s_looks.begin(), s_looks.end(), [&](const Entry& e) { return e.obj == obj; }), s_looks.end());
}

const Look* get(u32 obj) {
    for (const Entry& e : s_looks)
        if (e.obj == obj && guestPtr(obj) && pk32(obj + kVtAt) == e.vt) return &e.look;
    return nullptr;
}

bool drawLook(u32 instance, u32 matrix, u32& slot) {
    if (s_looks.empty()) return false;
    // (objects that went, or whose memory holds another object now, lose their look)
    s_looks.erase(std::remove_if(s_looks.begin(), s_looks.end(),
                                 [](const Entry& e) { return !guestPtr(e.obj) || pk32(e.obj + kVtAt) != e.vt; }),
                  s_looks.end());
    const bool hasMtx = guestPtr(matrix);
    for (const Entry& e : s_looks) {
        bool match = instance && instance == pk32(e.obj + kModelAt);
        if (!match && hasMtx) {
            const double dx = pkf(matrix + 0x0C) - pkf(e.obj + kPlaceAt), dy = pkf(matrix + 0x1C) - pkf(e.obj + kPlaceAt + 4),
                         dz = pkf(matrix + 0x2C) - pkf(e.obj + kPlaceAt + 8);
            match = std::isfinite(dx) && dx * dx + dy * dy + dz * dz < kSamePos * kSamePos;
        }
        if (!match) continue;
        gfx::WireStyle st = e.look.style;
        if (e.look.flicker > 0.f) st.alpha *= 1.f - std::clamp(e.look.flicker, 0.f, 1.f) * shimmer(now(), e.obj >> 4);
        slot = gfx::wireQueue(st);
        return true;
    }
    return false;
}

bool parse(const sol::table& t, Look& out, std::string& why) {
    const sol::object look = t["look"];
    if (look.valid() && look != sol::lua_nil && !(look.is<bool>() && look.as<bool>())) {
        if (!look.is<std::string>() || look.as<std::string>() != "wireframe") {
            why = "look: \"wireframe\" (the only look so far) or nil";
            return false;
        }
    }
    const auto num = [&](const char* k, float& v, float lo, float hi) {
        const sol::object o = t[k];
        if (!o.valid() || o == sol::lua_nil) return true;
        if (!o.is<double>() || !std::isfinite(o.as<double>())) {
            why = std::string(k) + ": a number";
            return false;
        }
        v = float(std::clamp(o.as<double>(), double(lo), double(hi)));
        return true;
    };
    gfx::WireStyle& s = out.style;
    sol::object col = t["colour"];
    if (!col.valid() || col == sol::lua_nil) col = t["color"];
    if (col.valid() && col != sol::lua_nil) {
        if (!col.is<sol::table>()) {
            why = "colour: {r, g, b} 0-255";
            return false;
        }
        const sol::table c = col.as<sol::table>();
        for (int k = 0; k < 3; k++) {
            const sol::optional<double> v = c[k + 1];
            if (!v || !std::isfinite(*v)) {
                why = "colour: {r, g, b} 0-255";
                return false;
            }
            s.rgb[k] = float(std::clamp(*v, 0.0, 255.0) / 255.0);
        }
    }
    if (!num("alpha", s.alpha, 0.f, 1.f) || !num("width", s.width, 0.25f, 16.f) || !num("crease", s.crease, 0.f, 180.f) ||
        !num("fill", s.fill, 0.f, 1.f) || !num("flicker", out.flicker, 0.f, 1.f))
        return false;
    const sol::object hidden = t["hidden"];
    if (hidden.is<bool>()) s.hidden = hidden.as<bool>();
    const sol::object layer = t["layer"];
    if (layer.valid() && layer != sol::lua_nil) {
        if (!layer.is<std::string>() || (layer.as<std::string>() != "front" && layer.as<std::string>() != "backdrop")) {
            why = "layer: \"front\" or \"backdrop\"";
            return false;
        }
        s.backdrop = layer.as<std::string>() == "backdrop";
    }
    return true;
}

sol::table toTable(sol::state_view lv, const Look& look) {
    sol::table t = lv.create_table();
    const gfx::WireStyle& s = look.style;
    t["look"] = "wireframe";
    t["colour"] = lv.create_table_with(1, std::lround(s.rgb[0] * 255.f), 2, std::lround(s.rgb[1] * 255.f), 3, std::lround(s.rgb[2] * 255.f));
    t["alpha"] = s.alpha, t["width"] = s.width, t["crease"] = s.crease, t["fill"] = s.fill;
    t["hidden"] = s.hidden, t["flicker"] = look.flicker;
    t["layer"] = s.backdrop ? "backdrop" : "front";
    return t;
}

}  // namespace rt::looks

namespace rt::lua::looks {
namespace lk = ::rt::looks;
namespace {
std::vector<u32> s_fromLua;  // the objects Lua gave a look (Ctrl+R takes them off)
bool none(const sol::object& o) { return !o.valid() || o == sol::lua_nil || (o.is<bool>() && !o.as<bool>()); }
}  // namespace

void bind(sol::state& lua) {
    sol::table world = ::rt::lua::apiTable(lua.lua_state(), "world");
    // world.set_look(handle, { look = "wireframe", colour = {r, g, b}, alpha, width, crease, fill, hidden, flicker })
    // -> true, or false and why: the object's model is drawn that way (any object, as world.set_position takes it).
    // Fields left out keep the object's current look's (or the defaults). world.set_look(handle, nil): its own look again.
    world["set_look"] = [](double hd, sol::object arg) -> std::tuple<bool, std::string> {
        const u32 o = ::rt::worldspawn::anyObject(hd);
        if (!o) return {false, "no such object (gone?)"};
        const bool lookNone = arg.is<sol::table>() && arg.as<sol::table>().get<sol::optional<std::string>>("look") == std::string("none");
        if (none(arg) || lookNone) {
            lk::clear(o);
            return {true, ""};
        }
        if (!arg.is<sol::table>()) return {false, "a table ({ look = \"wireframe\", ... }) or nil"};
        lk::Look l;
        if (const lk::Look* cur = lk::get(o)) l = *cur;
        std::string why;
        if (!lk::parse(arg.as<sol::table>(), l, why)) return {false, why};
        lk::set(o, l);
        if (std::find(s_fromLua.begin(), s_fromLua.end(), o) == s_fromLua.end()) s_fromLua.push_back(o);
        return {true, ""};
    };
    // world.get_look(handle) -> the look's table (as set_look takes it), or nil: its own look (or no such object)
    world["get_look"] = [](sol::this_state ts, double hd) -> sol::object {
        const u32 o = ::rt::worldspawn::anyObject(hd);
        const lk::Look* l = o ? lk::get(o) : nullptr;
        if (!l) return sol::make_object(ts, sol::lua_nil);
        return sol::make_object(ts, lk::toTable(sol::state_view(ts), *l));
    };
}

void reset() {
    for (u32 o : s_fromLua) lk::clear(o);
    s_fromLua.clear();
}

}  // namespace rt::lua::looks
