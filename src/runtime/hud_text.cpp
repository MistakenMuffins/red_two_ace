// The game's centre text and counter text for Lua mods: see hud_text.h.
#include "hud_text.h"
#include "control.h"
#include "game_addrs.h"

#include "game_funcs.h"
#include "hud_panels.h"
#include "lua_voice.h"
#include "runtime.h"

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace rt::lua::hudtext {
namespace {
// (functionNames.txt names, not in the generated game_funcs.h yet)
constexpr auto& ScriptTextCenterShow = gfn::ScriptTextCenterShow;   // ScriptTextCenterShow? (text object, A03 record)
constexpr auto& ScriptTextCounterShow = gfn::ScriptTextCounterShow;  // ScriptTextCounterShow? (text object, A04 record)
constexpr auto& ScriptTextCreate = gfn::ScriptTextCreate;       // ScriptTextCreate? (0x6C bytes): its font and 4 text slots
constexpr gaddr::GameAddr kHud = gaddr::kHud;  // the HUD object; +0xBB8 the script text object (A03 / A04 / A05 ops)
// The script text object: centre text slots 2 and 3 (0x18 each: +0x48 / +0x60 the state, 0 off, 3 fading out),
// the counter line (+0x30 state, +0x20 its words: an entry's +0x94, read again every frame)
constexpr u32 kCentreState2 = 0x48, kCounterState = 0x30, kCounterWords = 0x20;

// Port arena +0x7C400 .. +0x7CD80 (mission_grid.cpp has +0x7C000 .. +0x7C400), saved in states: the one-entry text
// list, our op record, then three text entries (centre slot 2, centre slot 3, counter)
constexpr u32 kBase = kPortArena + 0x7C400u;
constexpr u32 kList = kBase, kRecord = kBase + 0x10u, kRecordKey = 0x10u, kKeyMax = 0x60u;
constexpr u32 kEntries = kBase + 0x80u, kEntry = 0x300u, kWords = 0x94u, kChars = (kEntry - kWords) / 2u - 1u;
static_assert(kRecord + kRecordKey + kKeyMax <= kEntries && kEntries + 3u * kEntry <= kPortScratch);
// our entries' key: the game looks up "InGame/" + the record's key
const char* const kOwnKey = "aceloader/text";
constexpr float kGameScale = 0.75f;  // the size of the game's mission texts (entry +0x80)

struct Ask {
    enum Kind { Announce, CloseAnnounce, Counter, CloseCounter } kind = Announce;
    std::string text;  // a mod's own words (UTF-8), or
    std::string key;   // a game text, "InGame/<key>"
    float secs = 2.0f, size = 1.0f;
    int counter = -1;  // the counter '@' shows (-1: '@' left out)
    u32 voice = 0;
    bool coloured = false;  // color = ...: the centre text in that colour (else the game's gold, [r13-0x68C8] FBE351)
    u8 rgb[3] = {};
};
std::vector<Ask> s_asks;


u32 floatBits(float f) {
    u32 b;
    std::memcpy(&b, &f, 4);
    return b;
}

void writeKey(u32 at, const std::string& key) {
    for (u32 i = 0; i < kKeyMax; i++) wr8(at + i, i < key.size() && i + 1 < kKeyMax ? u8(key[i]) : u8(0));
}

// Our text entry: key "InGame/aceloader/text", the size, the words as UTF-16 (big-endian, as the game's; characters
// past 0xFFFF become '?'; '@' left out unless the counter shows there)
void writeEntry(u32 e, const std::string& text, float size, bool keepAt) {
    const std::string key = std::string("InGame/") + kOwnKey;
    for (u32 i = 0; i < 0x80u; i++) wr8(e + i, i < key.size() ? u8(key[i]) : u8(0));
    wr32(e + 0x80, floatBits(kGameScale * size));
    wr32(e + 0x84, 0x00200000u), wr32(e + 0x88, 0), wr16(e + 0x8C, 1);
    u32 at = 0;
    for (size_t i = 0; i < text.size() && at < kChars;) {
        const u8 b = u8(text[i]);
        const int len = b < 0x80 ? 1 : (b >> 5) == 6 ? 2 : (b >> 4) == 14 ? 3 : (b >> 3) == 30 ? 4 : 1;
        u32 cp = len == 1 ? (b < 0x80 ? b : u32('?')) : len == 2 ? (b & 0x1Fu) : len == 3 ? (b & 0x0Fu) : (b & 0x07u);
        for (int k = 1; k < len; k++) cp = (cp << 6) | (i + size_t(k) < text.size() ? u8(text[i + size_t(k)]) & 0x3Fu : 0u);
        i += size_t(len);
        if (cp > 0xFFFF) cp = '?';
        if (cp == '@' && !keepAt) continue;
        wr16(e + kWords + at * 2, u16(cp));
        at++;
    }
    wr16(e + kWords + at * 2, 0);
    wr16(e + 0x8E, u16(at));
}

// Runs a show call with the game's text list swapped for our one entry (own words), or as it is (a game key)
void showWith(Ctx& c, u32 obj, u32 entry, bool own, void (*fn)(Ctx&)) {
    if (!own) {
        ::rt::control::guestCall(c, fn, obj, kRecord);
        return;
    }
    const u32 countAt = gaddr::textTableCount(), listAt = gaddr::textTableList();  // (the game's texts)
    const u32 count = rd32(countAt), list = rd32(listAt);
    wr32(kList, entry);
    wr32(countAt, 1), wr32(listAt, kList);
    ::rt::control::guestCall(c, fn, obj, kRecord);
    wr32(countAt, count), wr32(listAt, list);
}

// The op record the show functions read: +0 op, +2 where the key is (from +4), then the op's own bytes
void writeRecord(u8 op, const std::string& key) {
    for (u32 i = 0; i < kRecordKey; i++) wr8(kRecord + i, 0);
    wr8(kRecord, op), wr16(kRecord + 2, u16(kRecordKey - 4));
    writeKey(kRecord + kRecordKey, key);
}

void run(Ctx& c, u32 obj, const Ask& a) {
    const bool own = a.key.empty();
    switch (a.kind) {
    case Ask::Announce: {
        // ScriptTextCenterShow? puts the words in slot 2, or slot 3 while slot 2 is in use (and fades slot 2 out)
        const u32 slot = rd32(obj + kCentreState2) == 0 ? 0u : 1u;
        const u32 e = kEntries + slot * kEntry;
        if (own) writeEntry(e, a.text, a.size, true);
        writeRecord(3, own ? kOwnKey : a.key);
        wr32(kRecord + 4, floatBits(a.secs)), wr8(kRecord + 8, 1);
        showWith(c, obj, e, own, ScriptTextCenterShow);
        // its colour: the slot's font text (+4 of slot 2 / 3) colour 0, as TextSetColor 7FD3EA00 writes it (+0x1C r g b a);
        // the game sets its gold there on every show, so the next text is gold again unless it asks too (2026-12-13)
        if (a.coloured)
            if (const u32 t = rd32(obj + (2u + slot) * 0x18u + 4u); guestPtr(t))
                wr8(t + 0x1C, a.rgb[0]), wr8(t + 0x1D, a.rgb[1]), wr8(t + 0x1E, a.rgb[2]);
        if (a.voice) voice::queue(a.voice);
        break;
    }
    case Ask::CloseAnnounce:
        writeRecord(3, kOwnKey);
        wr8(kRecord + 8, 0);  // (byte +8 = 0: both slots fade out)
        ::rt::control::guestCall(c, ScriptTextCenterShow, obj, kRecord);
        break;
    case Ask::Counter: {
        const u32 e = kEntries + 2u * kEntry;
        const u32 state = rd32(obj + kCounterState);
        if (own && (state == 1 || state == 2) && rd32(obj + kCounterWords) == e + kWords && a.counter < 0) {
            writeEntry(e, a.text, 1.0f, false);  // shown already: new words only (the game reads them every frame)
            break;
        }
        if (own) writeEntry(e, a.text, 1.0f, a.counter >= 0);
        writeRecord(4, own ? kOwnKey : a.key);
        wr8(kRecord + 4, 1), wr8(kRecord + 5, u8(a.counter >= 0 ? a.counter : 0));
        showWith(c, obj, e, own, ScriptTextCounterShow);
        break;
    }
    case Ask::CloseCounter:
        if (rd32(obj + kCounterState) == 0) break;  // (closing a hidden line would show it)
        writeRecord(4, kOwnKey);
        wr8(kRecord + 4, 0);
        ::rt::control::guestCall(c, ScriptTextCounterShow, obj, kRecord);
        break;
    }
}

// text or {text | key, ...} -> an Ask (a Lua error for anything else)
Ask askOf(Ask::Kind kind, const sol::object& arg, sol::optional<double> secs, const char* fn) {
    Ask a;
    a.kind = kind;
    if (arg.is<sol::table>()) {
        const sol::table t = arg.as<sol::table>();
        if (const sol::optional<std::string> k = t["key"]) a.key = *k;
        else if (const sol::optional<std::string> s = t["text"]) a.text = *s;
        else throw sol::error(std::string(fn) + ": the table needs text or key");
        a.secs = float(t.get_or("secs", 2.0));
        a.size = float(t.get_or("size", 1.0));
        a.counter = t.get_or("counter", -1);
        a.voice = t.get_or("voice", 0u);
        // color = "red" / "#rrggbb" / {r, g, b} (hud.announce only)
        sol::object col = t["color"];
        if (!col.valid() || col.get_type() == sol::type::lua_nil) col = t["colour"];
        if (col.valid() && col.get_type() != sol::type::lua_nil) {
            unsigned v = 0;
            bool ok = true;
            if (col.get_type() == sol::type::string) {
                const std::string s = col.as<std::string>();
                static const struct { const char* n; unsigned v; } kNamed[] = {
                    {"red", 0xFF3030}, {"orange", 0xFF9A1E}, {"yellow", 0xFFE040}, {"gold", 0xFBE351}, {"green", 0x50E060},
                    {"blue", 0x50A0FF}, {"white", 0xFFFFFF}, {"grey", 0xA0A0A0}};
                ok = false;
                for (const auto& n : kNamed)
                    if (s == n.n) v = n.v, ok = true;
                if (!ok && s.size() == 7 && s[0] == '#') ok = std::sscanf(s.c_str() + 1, "%6x", &v) == 1;
            } else if (col.is<sol::table>()) {
                const sol::table ct = col.as<sol::table>();
                v = (unsigned(ct.get_or(1, 255)) & 0xFF) << 16 | (unsigned(ct.get_or(2, 255)) & 0xFF) << 8 | (unsigned(ct.get_or(3, 255)) & 0xFF);
            } else ok = false;
            if (!ok) throw sol::error(std::string(fn) + ": color is a name (red, orange, ...), \"#rrggbb\" or {r, g, b}");
            a.coloured = true, a.rgb[0] = u8(v >> 16), a.rgb[1] = u8(v >> 8), a.rgb[2] = u8(v);
        }
    } else if (arg.get_type() == sol::type::string) {
        a.text = arg.as<std::string>();
        if (secs) a.secs = float(*secs);
    } else if (arg.get_type() == sol::type::number) {  // (a number on its own: "12")
        char buf[32];
        std::snprintf(buf, sizeof buf, "%.14g", arg.as<double>());
        a.text = buf;
        if (secs) a.secs = float(*secs);
    } else {
        throw sol::error(std::string(fn) + ": text is a string or a table {text = ... | key = ...}");
    }
    if (a.key.size() + 1 > kKeyMax) throw sol::error(std::string(fn) + ": key is too long");
    if (!(a.secs > 0.0f) || a.secs > 600.0f) throw sol::error(std::string(fn) + ": secs is 0 - 600");
    if (!(a.size >= 0.25f && a.size <= 4.0f)) throw sol::error(std::string(fn) + ": size is 0.25 - 4");
    if (a.counter < -1 || a.counter > 127) throw sol::error(std::string(fn) + ": counter is 0 - 127");
    return a;
}

Ask closing(Ask::Kind kind) {
    Ask a;
    a.kind = kind;
    return a;
}

void push(Ask a) {
    if (s_asks.size() < 32) s_asks.push_back(std::move(a));
}
}  // namespace

void bind(sol::state& lua) {
    sol::table h = ::rt::lua::apiTable(lua.lua_state(), "hud");
    h["announce"] = [](sol::object arg, sol::optional<double> secs) { push(askOf(Ask::Announce, arg, secs, "hud.announce")); };
    h["close_announce"] = [] { push(closing(Ask::CloseAnnounce)); };
    h["counter"] = [](sol::object arg) { push(askOf(Ask::Counter, arg, sol::nullopt, "hud.counter")); };
    h["close_counter"] = [] { push(closing(Ask::CloseCounter)); };
}

void reset() { s_asks.clear(); }

// The script text object. HudUpdate? 7FCCB1FC makes it only in l00 and l15 (the levels whose scripts show texts);
// elsewhere it is made here the first time a mod asks, as HudUpdate? does (OperatorNew 0x6C, ScriptTextCreate?).
// From then on the game updates and draws it (HudUpdate? / HudDraw? check +0xBB8 every frame), HudFree? 7FCCB1xx
// deletes it at the mission's end (7FCFEA08) and HudInit? sets +0xBB8 to 0 for the next mission. Only while the
// player flies (hudui::shown), so never between missions.
namespace {
u32 textObject(Ctx& c) {
    u32 obj = rd32(kHud + 0xBB8);
    if (obj || !::rt::hudui::shown()) return obj;
    obj = ::rt::control::guestCall(c, gfn::OperatorNew, 0x6C, 0);
    if (!guestPtr(obj)) return 0;
    ::rt::control::guestCall(c, ScriptTextCreate, obj, 0);
    wr32(kHud + 0xBB8, obj);
    logf("lua", "hud.announce: made the game's mission text object (%08X)", obj);
    return obj;
}
}  // namespace

void frame(Ctx& c, bool inMission) {
    if (s_asks.empty()) return;
    const u32 obj = inMission ? textObject(c) : 0u;
    if (guestPtr(obj))
        for (const Ask& a : s_asks) run(c, obj, a);
    else
        logf("lua", "hud.announce / counter: dropped (only while flying in a mission)");
    s_asks.clear();
}
}  // namespace rt::lua::hudtext
