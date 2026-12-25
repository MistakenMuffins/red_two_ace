// Voice lines for Lua mods: see lua_voice.h.
#include "lua_voice.h"
#include "control.h"
#include "lua_core.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"
#include "ext.h"

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <vector>

namespace rt {
namespace {
constexpr gaddr::GameAddr kVoiceManager = gaddr::kVoiceManager;      // the voice manager (VoiceEnqueue / VoiceUpdate)
constexpr gaddr::GameAddr kVoiceNow = kVoiceManager + 0x110;  // handle of the line playing now, -1 none (VoiceUpdate)

struct Start {
    u32 id;        // script id = voiceDir entry + 1
    u32 category;  // VoiceEnqueue's r5
    u32 handle;
};
std::mutex s_mu;
std::vector<Start> s_started;  // (s_mu) from the VoiceStart hook, handed to Lua by frame()
std::vector<u32> s_play;       // voice.play ids, queued by frame() (guest thread)
constexpr u32 kMaxId = 0xF6B;  // VoiceStart refuses entries above 0xF6A (id 3947)
// the subtitle editor's asks (render thread), taken by frame()
std::atomic<u32> s_playNow{0};
std::atomic<bool> s_stopNow{false};
std::atomic<u32> s_nowId{0};
std::atomic<bool> s_inMission{false};
std::mutex s_heardMu;
u32 s_heardId = 0;
double s_heardSecs = 0.0;
std::chrono::steady_clock::time_point s_startedAt;


const char* const kKinds[] = {"script", "pilot", "wingman_hit", "cutscene", "sequence", "wingmen", "commentary"};
const char* kindOf(u32 category) { return category < 7 ? kKinds[category] : "other"; }
}  // namespace

// VoiceStart 7FD521EC (entry r3, r4, category r5) -> handle r3 (-1: refused, entry above 0xF6A): called only by
// VoiceUpdate when it takes the next queued line. The game's code runs unchanged; we note what started.
void hle_VoiceStart(Ctx& c) {
    const u32 entry = c.r[3] & 0xFFFF, category = c.r[5];
    gfn::VoiceStart_orig(c);
    const u32 handle = c.r[3];
    if (handle == 0xFFFFFFFFu) return;
    std::lock_guard lk(s_mu);
    if (s_started.size() < 64) s_started.push_back({entry + 1, category, handle});
}

namespace lua::voice {
namespace {
struct Handler {
    bool start;
    Callback fn;
};
std::vector<Handler> s_handlers;
// the line Lua was told about (voice_start sent, voice_end not yet)
bool s_playing = false;
Start s_cur{};

void emitStart(const Start& s) {
    for (size_t i = 0; i < s_handlers.size(); i++) {  // (by index: a handler may add handlers)
        if (!s_handlers[i].start) continue;
        const Callback cb = s_handlers[i].fn;
        sol::table info = state().create_table();
        info["category"] = s.category;
        info["kind"] = kindOf(s.category);
        // a line changed in a tool (the subtitle editor) and not yet re-read by the mod: info.edit = {text, secs,
        // speaker, lang} (ext.h voiceEdit)
        if (ext::VoiceEdit o; ext::voiceEdit(s.id, o)) {
            sol::table e = state().create_table();
            e["text"] = o.text;
            e["lang"] = o.lang;
            if (o.secs > 0) e["secs"] = o.secs;
            if (!o.speaker.empty()) e["speaker"] = o.speaker;
            info["edit"] = e;
        }
        call(cb, s.id, info);
    }
}
void emitEnd(u32 id) {
    for (size_t i = 0; i < s_handlers.size(); i++) {
        if (s_handlers[i].start) continue;
        const Callback cb = s_handlers[i].fn;
        call(cb, id);
    }
}
void end() {
    if (!s_playing) return;
    s_playing = false;
    s_nowId = 0;
    {
        std::lock_guard lk(s_heardMu);
        s_heardId = s_cur.id;
        s_heardSecs = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_startedAt).count();
    }
    emitEnd(s_cur.id);
}
}  // namespace

bool isEvent(const std::string& name) { return name == "voice_start" || name == "voice_end"; }
void addEvent(const std::string& name, const Callback& fn) { s_handlers.push_back({name == "voice_start", fn}); }

void bind(sol::state& lua) {
    sol::table v = ::rt::lua::apiTable(lua.lua_state(), "voice");  // (voice.play_order is added by wingman_cmd.cpp first)
    v["playing"] = [](sol::this_state ts) -> sol::object {
        return s_playing ? sol::make_object(ts, s_cur.id) : sol::make_object(ts, sol::lua_nil);
    };
    v["kind"] = [](u32 category) { return std::string(kindOf(category)); };
    // voice.play(id): queues the line like a mission script's "voice N" (VoiceEnqueue, category 0); it plays when
    // the lines before it are done. Only in a mission; false when the id is out of range.
    v["play"] = [](sol::object id) {
        if (!id.is<double>()) throw sol::error("voice.play(id): id is a number (the script id, 1 - 3947)");
        const double d = id.as<double>();
        if (d < 1 || d > kMaxId || d != double(u32(d))) return false;
        if (s_play.size() < 16) s_play.push_back(u32(d));
        return true;
    };
}

void queue(u32 id) {
    if (id >= 1 && id <= kMaxId && s_play.size() < 16) s_play.push_back(id);
}

void reset() {
    s_handlers.clear();
    s_playing = false;
    s_play.clear();
    std::lock_guard lk(s_mu);
    s_started.clear();
}

void playNow(u32 id) {
    if (id >= 1 && id <= kMaxId) s_playNow = id;
}
void stopNow() { s_stopNow = true; }
u32 nowPlaying() { return s_nowId.load(); }
bool inMission() { return s_inMission.load(); }
void lastHeard(u32& id, double& secs) {
    std::lock_guard lk(s_heardMu);
    id = s_heardId, secs = s_heardSecs;
}

void frame(Ctx& c, bool inMission) {
    s_inMission = inMission;
    // the subtitle editor: stop (and empty the queue) first, then its line goes in alone
    const u32 now = s_playNow.exchange(0);
    if (s_stopNow.exchange(false) || now) {
        if (inMission) {
            ::rt::control::guestCall(c, [](Ctx&) {}, gfn::VoiceQueueClear);
            ::rt::control::guestCall(c, [](Ctx&) {}, gfn::VoiceStopAll);
        }
    }
    if (now && inMission) ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = now - 1, t.r[4] = 0x40, t.r[5] = 0; }, gfn::VoiceEnqueue);
    if (inMission) {
        for (const u32 id : s_play)
            ::rt::control::guestCall(c, [&](Ctx& t) { t.r[3] = id - 1, t.r[4] = 0x40, t.r[5] = 0; }, gfn::VoiceEnqueue);  // (through the hook: the overlay logs it too)
    }
    s_play.clear();
    std::vector<Start> started;
    {
        std::lock_guard lk(s_mu);
        started.swap(s_started);
    }
    for (const Start& s : started) {
        end();  // (a new line: the last one is over)
        s_cur = s;
        s_playing = true;
        s_nowId = s.id;
        s_startedAt = std::chrono::steady_clock::now();
        emitStart(s);
    }
    // the line ends when the voice manager lets its handle go (-1) or starts another one
    if (s_playing && peekGuest32(kVoiceNow) != s_cur.handle) end();
}
}  // namespace lua::voice
}  // namespace rt
