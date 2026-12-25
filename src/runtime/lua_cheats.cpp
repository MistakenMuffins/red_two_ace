// The Lua side of the cheats (lua_cheats.h, cheats.h). See API\LUA-API.md, section "cheats".
#include "lua_cheats.h"

#include "cheats.h"
#include "lang.h"

namespace rt::lua::cheats {
namespace {
namespace c = rt::cheats;

const char* kindName(c::Kind k) { return k == c::Kind::Toggle ? "toggle" : k == c::Kind::Number ? "number" : "action"; }

const c::Info& need(const std::string& name, const char* fn) {
    const c::Info* i = c::find(name);
    if (!i) {
        std::string names;
        for (const c::Info& x : c::list()) names += (names.empty() ? "" : ", ") + std::string(x.name);
        throw sol::error(std::string(fn) + ": no cheat \"" + name + "\" (names: " + names + ")");
    }
    return *i;
}

sol::object valueOf(sol::this_state ts, const c::Info& i) {
    if (i.kind == c::Kind::Action) return sol::make_object(ts, sol::lua_nil);
    const double v = c::get(i.name);
    if (i.kind == c::Kind::Toggle) return sol::make_object(ts, v != 0);
    return sol::make_object(ts, v);
}

sol::table infoTable(sol::this_state ts, const c::Info& i) {
    sol::state_view l(ts);
    sol::table t = l.create_table();
    t["name"] = i.name;
    t["label"] = rt::lang::text(i.label);  // (the table keeps text keys)
    t["help"] = rt::lang::text(i.help);
    t["kind"] = kindName(i.kind);
    t["available"] = i.available;
    if (i.kind == c::Kind::Number) {
        t["min"] = i.min, t["max"] = i.max, t["step"] = i.step, t["default"] = i.def;
    }
    t["value"] = valueOf(ts, i);
    return t;
}
}  // namespace

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("cheats");
    t["list"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table out = l.create_table();
        int n = 1;
        for (const c::Info& i : c::list()) out[n++] = infoTable(ts, i);
        return out;
    };
    t["info"] = [](sol::this_state ts, const std::string& name) { return infoTable(ts, need(name, "cheats.info")); };
    t["get"] = [](sol::this_state ts, const std::string& name) { return valueOf(ts, need(name, "cheats.get")); };
    t["set"] = [](const std::string& name, sol::object value) {
        const c::Info& i = need(name, "cheats.set");
        if (i.kind == c::Kind::Action) throw sol::error("cheats.set: \"" + name + "\" is an action: use cheats.run");
        if (!i.available) {
            log("cheats.set: \"%s\" is not built yet (by %s)", i.name, modName(currentMod()));
            return false;
        }
        double v;
        if (value.is<bool>()) v = value.as<bool>() ? 1.0 : 0.0;
        else if (value.is<double>()) v = value.as<double>();
        else throw sol::error("cheats.set: \"" + name + "\" takes " + (i.kind == c::Kind::Toggle ? "true or false" : "a number"));
        return c::set(name, v, modName(currentMod()));
    };
    t["toggle"] = [](sol::this_state ts, const std::string& name) {
        const c::Info& i = need(name, "cheats.toggle");
        if (i.kind != c::Kind::Toggle) throw sol::error("cheats.toggle: \"" + name + "\" is not an on / off cheat");
        if (i.available) c::set(name, c::get(name) != 0 ? 0.0 : 1.0, modName(currentMod()));
        return valueOf(ts, i);
    };
    t["run"] = [](const std::string& name) {
        const c::Info& i = need(name, "cheats.run");
        if (i.kind != c::Kind::Action) throw sol::error("cheats.run: \"" + name + "\" is not an action: use cheats.set");
        return c::run(name, modName(currentMod()));
    };
    t["reset"] = []() { c::resetAll(modName(currentMod())); };
    t["summary"] = []() { return c::summary(); };
}

}  // namespace rt::lua::cheats
