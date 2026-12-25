// Sound effects for Lua: see sfx_event.h.
#include "sfx_event.h"

#include "cutscene.h"
#include "game_constants.h"
#include "runtime.h"

#include <string>
#include <tuple>
#include <vector>

namespace rt::sfxevent {
namespace {
constexpr size_t kMaxNoted = 64;  // a frame's sounds handed over at most (a burst of shots past it is dropped)

struct Played {
    u32 id, from;
    int how;
    bool hasPlace;
    double pos[3];
};
std::vector<rt::lua::Callback> s_handlers;  // events.on("sfx")
std::vector<Played> s_played;               // noted this frame
}  // namespace

void note(u32 id, int how, u32 matrix, u32 from) {
    if (s_handlers.empty() || s_played.size() >= kMaxNoted || id == 0 || id >= u32(r2const::kSoundCount)) return;  // (0: the empty entry)
    Played p{id, from, how, false, {0, 0, 0}};
    if (how == 1 && guestPtr(matrix)) {
        p.hasPlace = true;
        for (u32 i = 0; i < 3; i++) p.pos[i] = pkf(matrix + 0x24 + 4 * i);
    }
    s_played.push_back(p);
}

void frame() {
    if (s_played.empty()) return;
    const std::vector<Played> played = std::move(s_played);
    s_played.clear();
    if (s_handlers.empty()) return;
    static const char* const kHow[] = {"2d", "3d", "at", "loop"};
    sol::state_view lv(rt::lua::state());
    for (const Played& p : played) {
        sol::table e = lv.create_table();
        e["id"] = p.id, e["how"] = kHow[p.how & 3], e["from"] = p.from;
        if (p.hasPlace) e["x"] = p.pos[0], e["y"] = p.pos[1], e["z"] = p.pos[2];
        for (size_t i = 0; i < s_handlers.size(); i++) {  // (by index: a handler may add handlers)
            const rt::lua::Callback cb = s_handlers[i];
            rt::lua::call(cb, e);
        }
    }
}
}  // namespace rt::sfxevent

namespace rt::lua::sfxevent {
namespace se = rt::sfxevent;

bool isEvent(const std::string& name) { return name == "sfx"; }
void addEvent(const std::string&, const Callback& fn) { se::s_handlers.push_back(fn); }

void reset() {
    se::s_handlers.clear();
    se::s_played.clear();
    rt::cutscene::clearSoundNames();
}

void bind(sol::state& lua) {
    sol::table sfx = lua["sfx"];
    const auto checkId = [](int id, const char* what) {
        if (id < 0 || id >= r2const::kSoundCount)
            throw sol::error(std::string(what) + ": a sound is 0-" + std::to_string(r2const::kSoundCount - 1));
    };
    sfx["get_name"] = [checkId](int id, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        checkId(id, "sfx.get_name");
        std::string name, category;
        if (!rt::cutscene::soundName(id, name, category)) return {sol::lua_nil, sol::lua_nil};
        return {sol::make_object(ts, name), sol::make_object(ts, category)};
    };
    sfx["set_name"] = [checkId](int id, const std::string& name, sol::optional<std::string> category) {
        checkId(id, "sfx.set_name");
        if (name.size() > 120 || category.value_or("").size() > 40) throw sol::error("sfx.set_name: a name is at most 120 bytes, a category 40");
        std::string cat = category.value_or(""), was;
        if (!category) rt::cutscene::soundName(id, was, cat);  // (no category: it keeps its own)
        rt::cutscene::setSoundName(id, name, cat);
    };
}
}  // namespace rt::lua::sfxevent
