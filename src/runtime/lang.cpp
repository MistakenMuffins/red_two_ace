// One language for the whole game (lang.h). Text files are read as data with a small parser (never run as Lua).
#include "lang.h"

#include "lua_core.h"
#include "mod_list.h"
#include "mods.h"
#include "runtime.h"
#include "settings.h"

#include <SDL3/SDL.h>
#include <sol/sol.hpp>

#include <cctype>
#include <cstdio>
#include <map>
#include <set>
#include <mutex>
#include <unordered_map>

namespace fs = std::filesystem;

namespace rt::lang {
namespace {

// fopen for a path with any letters (Windows: the wide name)
FILE* openRead(const fs::path& p) {
#ifdef _WIN32
    return _wfopen(p.c_str(), L"rb");
#else
    return fopen(p.c_str(), "rb");
#endif
}

using Table = std::unordered_map<std::string, std::string>;
std::mutex s_mutex;
std::map<std::string, Table> s_cache;  // "<dir>|<code>" -> its texts (empty when the file isn't there)

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// ---- the text file: return { KEY = "text", ["KEY"] = 'text', ... } with -- comments ----------------------------
struct Parser {
    const std::string& s;
    size_t i = 0;
    std::string why;
    void space() {
        for (;;) {
            while (i < s.size() && isspace(u8(s[i]))) i++;
            if (s.compare(i, 4, "--[[") == 0) {
                const size_t e = s.find("]]", i + 4);
                i = e == std::string::npos ? s.size() : e + 2;
            } else if (s.compare(i, 2, "--") == 0) {
                while (i < s.size() && s[i] != '\n') i++;
            } else {
                return;
            }
        }
    }
    bool string(std::string& out) {
        if (i >= s.size() || (s[i] != '"' && s[i] != '\'')) return false;
        const char q = s[i++];
        out.clear();
        while (i < s.size() && s[i] != q) {
            char ch = s[i++];
            if (ch == '\n') return why = "a text runs past the end of its line", false;
            if (ch == '\\' && i < s.size()) {
                ch = s[i++];
                if (ch == 'n') ch = '\n';
                else if (ch == 't') ch = '\t';
            }
            out += ch;
        }
        if (i >= s.size()) return why = "a text has no closing quote", false;
        i++;
        return true;
    }
    // a value that is not a text ({ ... } tables, numbers: another use of the same file, such as the subtitles mod's
    // lines by id): stepped over, so the file's texts still count
    bool skipValue() {
        if (i < s.size() && s[i] == '{') {
            int depth = 0;
            std::string scratch;
            while (i < s.size()) {
                if (s[i] == '"' || s[i] == '\'') {
                    if (!string(scratch)) return false;
                    continue;
                }
                if (s.compare(i, 2, "--") == 0) {
                    space();
                    continue;
                }
                if (s[i] == '{') depth++;
                else if (s[i] == '}' && --depth == 0) return i++, true;
                i++;
            }
            return why = "a { has no }", false;
        }
        const size_t from = i;
        while (i < s.size() && (isalnum(u8(s[i])) || s[i] == '.' || s[i] == '-' || s[i] == '_')) i++;
        return i > from || (why = "a value is not a text", false);
    }
    bool name(std::string& out) {
        out.clear();
        while (i < s.size() && (isalnum(u8(s[i])) || s[i] == '_')) out += s[i++];
        return !out.empty();
    }
    bool table(Table& t) {
        space();
        if (s.compare(i, 6, "return") == 0) i += 6;
        space();
        if (i >= s.size() || s[i] != '{') return why = "it does not start with return {", false;
        i++;
        for (;;) {
            space();
            if (i < s.size() && s[i] == '}') return true;
            std::string key, value;
            if (i < s.size() && s[i] == '[') {
                i++, space();
                if (!string(key) && !name(key)) return why.empty() ? (why = "[ needs a quoted key", false) : false;
                space();
                if (i >= s.size() || s[i] != ']') return why = "a [\"key\"] has no ]", false;
                i++;
            } else if (!name(key)) {
                return why = "a key is letters, digits and _ (or [\"any key\"])", false;
            }
            space();
            if (i >= s.size() || s[i] != '=') return why = "no = after " + key, false;
            i++, space();
            if (!string(value)) {
                if (!why.empty() || !skipValue()) return why.empty() ? (why = key + "'s text is not in quotes", false) : false;
                space();
                if (i < s.size() && (s[i] == ',' || s[i] == ';')) i++;
                continue;
            }
            // "a" .. "b": joined (long texts over several lines)
            for (;;) {
                space();
                if (s.compare(i, 2, "..") != 0) break;
                i += 2, space();
                std::string more;
                if (!string(more)) return why.empty() ? (why = key + ": .. needs a text after it", false) : false;
                value += more;
            }
            t[key] = value;
            space();
            if (i < s.size() && (s[i] == ',' || s[i] == ';')) i++;
        }
    }
};

const Table& tableOf(const fs::path& dir, const std::string& lang) {
    const std::string id = utf8Of(dir) + "|" + lang;
    if (auto it = s_cache.find(id); it != s_cache.end()) return it->second;
    Table& t = s_cache[id];
    const fs::path p = dir / "text" / pathOf(lang + ".lua");
    std::error_code ec;
    if (!fs::is_regular_file(p, ec)) return t;
    std::string data;
    if (FILE* f = openRead(p)) {
        char buf[16384];
        for (size_t n; (n = fread(buf, 1, sizeof buf, f)) > 0;) data.append(buf, n);
        fclose(f);
    }
    if (data.size() >= 3 && data.compare(0, 3, "\xEF\xBB\xBF") == 0) data.erase(0, 3);  // (a UTF-8 mark from Notepad)
    Parser ps{data};
    Table read;
    if (ps.table(read)) {
        t = std::move(read);
        logf("lang", "%s: %zu texts", utf8Of(p).c_str(), t.size());
    } else {
        logf("lang", "%s: not read (%s, near byte %zu): its texts show in English", utf8Of(p).c_str(), ps.why.c_str(), ps.i);
    }
    return t;
}

// the game's own screens' folder: menus next to red_two.exe, else in the user folder (as lua_core loadMenus)
fs::path findMenusDir() {
    std::error_code ec;
    if (const char* base = SDL_GetBasePath(); base && *base)
        if (const fs::path p = pathOf(base) / "menus"; fs::is_directory(p, ec)) return p;
    if (const std::string user = mods::userDir(); !user.empty()) return pathOf(user) / "menus";
    return {};
}
const fs::path& menusDir() {
    static const fs::path dir = findMenusDir();  // (once: drawing asks for texts every frame)
    return dir;
}

// the shared Lua libraries' folder (leveleditor\_lib: require("core.x") runs them in the requiring mod's own
// environment, so their texts, _lib\text, are every mod's second place to look)
fs::path findLibDir() {
    std::error_code ec;
    for (const fs::path& root : modlist::coreRoots())
        if (const fs::path p = root / "_lib"; fs::is_directory(p, ec)) return p;
    return {};
}
const fs::path& libDir() {
    static const fs::path dir = findLibDir();
    return dir;
}

std::string fill(std::string s, const std::vector<std::string>& args) {
    for (size_t n = args.size(); n-- > 0;) {  // (from the last: %10 before %1)
        const std::string mark = "%" + std::to_string(n + 1);
        for (size_t at = s.find(mark); at != std::string::npos; at = s.find(mark, at + args[n].size())) s.replace(at, mark.size(), args[n]);
    }
    return s;
}

}  // namespace

const std::vector<Language>& languages() {
    static const std::vector<Language> list = {
        {"en", "ENGLISH"}, {"es", "ESPA\xC3\x91OL"}, {"fr", "FRAN\xC3\x87" "AIS"},
        {"de", "DEUTSCH"}, {"it", "ITALIANO"},       {"pt", "PORTUGU\xC3\x8AS"},
    };
    return list;
}

std::string code() {
    const std::string c = settings::get().language;
    for (const Language& l : languages())
        if (c == l.code) return c;
    return "en";
}

bool set(const std::string& c) {
    bool known = false;
    for (const Language& l : languages()) known = known || c == l.code;
    if (!known) return false;
    if (settings::get().language != c) {
        settings::get().language = c;
        settings::save();
        logf("lang", "language: %s (Lua reloads to build every screen in it)", c.c_str());
    }
    {
        std::lock_guard lock(s_mutex);
        s_cache.clear();  // (also a file edited by hand: read again)
    }
    lua::requestReload();
    return true;
}

std::string find(const fs::path& dir, const std::string& key) {
    if (dir.empty() || key.empty()) return {};
    std::lock_guard lock(s_mutex);
    const std::string c = code();
    const Table& t = tableOf(dir, c);
    if (auto it = t.find(key); it != t.end()) return it->second;
    if (c != "en") {
        const Table& en = tableOf(dir, "en");
        if (auto it = en.find(key); it != en.end()) return it->second;
    }
    return {};
}

std::string lookup(const fs::path& dir, const std::string& key, const std::vector<std::string>& args) {
    std::string s = find(dir, key);
    if (s.empty() && dir != libDir()) s = find(libDir(), key);
    if (s.empty()) {
        static std::mutex missingMutex;
        static std::set<std::string> missing;  // (each missing key logged once)
        std::lock_guard lock(missingMutex);
        if (missing.insert(utf8Of(dir) + "|" + key).second)
            logf("lang", "%s: no text for %s in en.lua: the key shows", utf8Of(dir / "text").c_str(), key.c_str());
        s = key;
    }
    return args.empty() ? s : fill(s, args);
}

std::string text(const std::string& key, const std::vector<std::string>& args) { return lookup(menusDir(), key, args); }

std::string textOr(const std::string& key, const std::string& base) {
    std::string s = find(menusDir(), key);
    return s.empty() ? base : s;
}

std::string modText(const std::string& dir, const std::string& key, const std::string& base) {
    if (dir.empty()) return base;
    std::string s = find(pathOf(dir), key);
    return s.empty() ? base : s;
}

std::string gameKey(const std::string& key) {
    if (key.empty() || code() == "en") return {};
    const fs::path dir = menusDir();
    if (dir.empty()) return {};
    std::lock_guard lock(s_mutex);
    const Table& t = tableOf(dir, code());
    auto it = t.find(key);
    return it == t.end() ? std::string() : it->second;
}

std::string fold(const std::string& s) {
    // Latin-1 Supplement (U+00C0 - U+00FF) and a few of Latin Extended-A / punctuation, without their marks
    static const char* const kLatin1[64] = {
        "A", "A", "A", "A", "A", "A", "AE", "C", "E", "E", "E", "E", "I", "I", "I", "I",   // C0 - CF
        "D", "N", "O", "O", "O", "O", "O", "x", "O", "U", "U", "U", "U", "Y", "TH", "ss",  // D0 - DF
        "a", "a", "a", "a", "a", "a", "ae", "c", "e", "e", "e", "e", "i", "i", "i", "i",   // E0 - EF
        "d", "n", "o", "o", "o", "o", "o", "/", "o", "u", "u", "u", "u", "y", "th", "y",   // F0 - FF
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const u8 b = u8(s[i]);
        if (b < 0x80) {
            out += char(b), i++;
            continue;
        }
        u32 cp = 0;
        size_t n = 0;
        if ((b & 0xE0) == 0xC0) cp = b & 0x1F, n = 1;
        else if ((b & 0xF0) == 0xE0) cp = b & 0x0F, n = 2;
        else if ((b & 0xF8) == 0xF0) cp = b & 0x07, n = 3;
        else {
            out += '?', i++;
            continue;
        }
        size_t k = 1;
        for (; k <= n && i + k < s.size() && (u8(s[i + k]) & 0xC0) == 0x80; k++) cp = (cp << 6) | (u8(s[i + k]) & 0x3F);
        i += k;
        if (k != n + 1) {
            out += '?';
            continue;
        }
        if (cp >= 0xC0 && cp <= 0xFF) out += kLatin1[cp - 0xC0];
        else if (cp == 0xA1) out += '!';          // ¡
        else if (cp == 0xBF) out += '?';          // ¿
        else if (cp == 0xAB || cp == 0xBB || cp == 0x201C || cp == 0x201D) out += '"';  // « » " "
        else if (cp == 0x2018 || cp == 0x2019) out += '\'';
        else if (cp == 0x2013 || cp == 0x2014) out += '-';
        else if (cp == 0x2026) out += "...";
        else if (cp == 0x152) out += "OE";
        else if (cp == 0x153) out += "oe";
        else out += '?';
    }
    return out;
}

namespace {
// lang.get(key, a, b, ...): the text in the chosen language from `dir`'s text\<code>.lua; %1 %2 ... = a, b ...
std::string getText(const fs::path& dir, const std::string& key, sol::this_state ts, sol::variadic_args va) {
    std::vector<std::string> args;
    sol::state_view lua(ts);
    sol::protected_function tostr = lua["tostring"];
    for (const sol::object o : va) {
        sol::protected_function_result r = tostr(o);
        args.push_back(r.valid() && r.get_type() == sol::type::string ? r.get<std::string>() : std::string("?"));
    }
    return lookup(dir, key, args);
}

void fillTable(sol::table t, const fs::path& dir) {
    t["code"] = [] { return code(); };
    t["set"] = [](const std::string& c) { return set(c); };
    t["list"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table list = l.create_table();
        int n = 0;
        for (const Language& x : languages()) list[++n] = l.create_table_with("code", x.code, "name", x.name, "on", code() == x.code);
        return list;
    };
    t["get"] = [dir](const std::string& key, sol::this_state ts, sol::variadic_args va) { return getText(dir, key, ts, va); };
}
}  // namespace

void bind(sol::state& lua) { fillTable(lua.create_named_table("lang"), menusDir()); }

sol::table forFolder(sol::state& lua, const fs::path& dir) {
    sol::table t = lua.create_table();
    fillTable(t, dir);
    return t;
}

}  // namespace rt::lang
