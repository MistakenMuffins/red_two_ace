// engine_scripts: tunables.h has the overview.
#include "tunables.h"

#include "runtime.h"

#include <SDL3/SDL_filesystem.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

namespace rt::tune {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::ordered_json;  // (a file keeps its order: defaults first, as declared)

struct Entry {
    float* var;
    std::string key;
    float def, lo, hi, scale;
    std::string about;
};
struct Group {
    std::vector<Entry> entries;
    std::map<std::string, float> pending;  // set() values not yet written (file value, not x scale)
    fs::file_time_type stamp{};
    bool seen = false;  // the file existed at the last check
};

// (function-local: RT_TUNE registers during static initialisation, in any file's order)
std::map<std::string, Group>& groups() {
    static std::map<std::string, Group> g;
    return g;
}

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

std::string& folderUtf8() {
    static std::string s;
    return s;
}

fs::path folderPath() {
    if (folderUtf8().empty()) {
        const char* base = SDL_GetBasePath();
        if (!base || !*base) return {};
        folderUtf8() = utf8Of(pathOf(base) / "engine_scripts");
    }
    return pathOf(folderUtf8());
}

// "12", "0.05", "20000": the shortest text that reads back as the same float
std::string number(float v) {
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof buf, v);
    return std::string(buf, r.ptr);
}

std::string aboutLine(const Entry& e) {
    return e.about + " (default " + number(e.def) + ", " + number(e.lo) + " to " + number(e.hi) + ")";
}

bool writeFile(const fs::path& p, const json& j) {
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << j.dump(2) << "\n";
    }
    fs::rename(tmp, p, ec);
    if (ec) {
        fs::remove(p, ec);
        fs::rename(tmp, p, ec);
    }
    return !ec;
}

// reads one group's file into its variables; adds missing keys (with their comment line) to the file
void load(const std::string& name, Group& g, const fs::path& file, bool exists) {
    json j = json::object();
    if (exists) {
        std::ifstream f(file, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        j = json::parse(ss.str(), nullptr, false);
        if (j.is_discarded() || !j.is_object()) {
            logf("engine", "%s.json: not valid JSON, kept the values it had (fix the file and save it again)", name.c_str());
            return;
        }
    }
    bool added = false;
    if (!j.contains("_about")) {
        j["_about"] = "Engine values (" + name + "). Edit and save while the game runs: picked up within a second. "
                      "Delete a line for its default. Lines starting with _ are notes.";
        added = true;
    }
    for (Entry& e : g.entries) {
        float v = e.def;
        if (!j.contains(e.key)) {
            j[e.key] = e.def;
            j["_" + e.key] = aboutLine(e);
            added = true;
        } else if (const json& x = j[e.key]; x.is_number()) {
            v = x.get<float>();
            if (!std::isfinite(v) || v < e.lo || v > e.hi) {
                const float c = std::isfinite(v) ? std::clamp(v, e.lo, e.hi) : e.def;
                logf("engine", "%s.json: %s = %s is outside %s to %s, using %s", name.c_str(), e.key.c_str(),
                     number(v).c_str(), number(e.lo).c_str(), number(e.hi).c_str(), number(c).c_str());
                v = c;
            }
        } else {
            logf("engine", "%s.json: %s is not a number, using the default %s", name.c_str(), e.key.c_str(),
                 number(e.def).c_str());
        }
        const float now = v * e.scale;
        if (*e.var != now)
            logf("engine", "%s.%s = %s%s", name.c_str(), e.key.c_str(), number(v).c_str(), v == e.def ? " (default)" : "");
        *e.var = now;
    }
    for (auto it = j.begin(); it != j.end(); ++it) {
        const std::string& k = it.key();
        if (k.empty() || k[0] == '_') continue;
        if (std::none_of(g.entries.begin(), g.entries.end(), [&](const Entry& e) { return e.key == k; }))
            logf("engine", "%s.json: unknown key \"%s\" ignored (a typo?)", name.c_str(), k.c_str());
    }
    if (added) {
        if (writeFile(file, j))
            logf("engine", "%s %s.json (defaults for the missing values)", exists ? "updated" : "wrote", name.c_str());
        else
            logf("engine", "could not write %s", utf8Of(file).c_str());
    }
    std::error_code ec;
    g.stamp = fs::last_write_time(file, ec);
    g.seen = !ec;
}

}  // namespace

float reg(float* var, const char* group, const char* key, float def, float lo, float hi, float scale,
          const char* about) {
    groups()[group].entries.push_back(Entry{var, key, def, lo, hi, scale, about ? about : ""});
    return def * scale;
}

void poll() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next{};
    static bool first = true;
    const clock::time_point now = clock::now();
    if (!first && now < next) return;
    next = now + std::chrono::seconds(1);
    flush();
    const fs::path dir = folderPath();
    if (dir.empty()) return;
    if (first) logf("engine", "engine_scripts: %s (%zu files)", folderUtf8().c_str(), groups().size());
    for (auto& [name, g] : groups()) {
        const fs::path file = dir / pathOf(name + ".json");
        std::error_code ec;
        const bool exists = fs::is_regular_file(file, ec);
        if (!first && exists) {
            const auto stamp = fs::last_write_time(file, ec);
            if (ec || (g.seen && stamp == g.stamp)) continue;
        }
        if (!first && !exists && !g.seen) continue;
        load(name, g, file, exists);  // (a deleted file is written again with the defaults)
    }
    first = false;
}

namespace {
std::mutex s_setLock;
std::chrono::steady_clock::time_point s_saveAt{};

Entry* find(const char* group, const char* key, Group** g = nullptr) {
    const auto it = groups().find(group);
    if (it == groups().end()) return nullptr;
    for (Entry& e : it->second.entries)
        if (e.key == key) {
            if (g) *g = &it->second;
            return &e;
        }
    return nullptr;
}
}  // namespace

float get(const char* group, const char* key) {
    const Entry* e = find(group, key);
    return e ? *e->var / e->scale : std::numeric_limits<float>::quiet_NaN();
}

float def(const char* group, const char* key) {
    const Entry* e = find(group, key);
    return e ? e->def : std::numeric_limits<float>::quiet_NaN();
}

void set(const char* group, const char* key, float value) {
    Group* g = nullptr;
    Entry* e = find(group, key, &g);
    if (!e || !std::isfinite(value)) return;
    value = std::clamp(value, e->lo, e->hi);
    std::lock_guard<std::mutex> lock(s_setLock);
    *e->var = value * e->scale;
    g->pending[e->key] = value;
    s_saveAt = std::chrono::steady_clock::now() + std::chrono::milliseconds(300);
}

void flush() {
    std::lock_guard<std::mutex> lock(s_setLock);
    if (std::chrono::steady_clock::now() < s_saveAt) return;
    const fs::path dir = folderPath();
    if (dir.empty()) return;
    for (auto& [name, g] : groups()) {
        if (g.pending.empty()) continue;
        const fs::path file = dir / pathOf(name + ".json");
        json j = json::object();
        if (std::ifstream f(file, std::ios::binary); f) {
            std::stringstream ss;
            ss << f.rdbuf();
            j = json::parse(ss.str(), nullptr, false);
            if (j.is_discarded() || !j.is_object()) j = json::object();
        }
        for (const auto& [k, v] : g.pending) j[k] = v;
        g.pending.clear();
        if (!writeFile(file, j)) {
            logf("engine", "could not write %s", utf8Of(file).c_str());
            continue;
        }
        std::error_code ec;
        g.stamp = fs::last_write_time(file, ec);  // (our own write: not read back; a missing note line comes at the next edit)
        g.seen = !ec;
        logf("engine", "%s.json saved from the launcher", name.c_str());
    }
}

const char* folder() {
    folderPath();
    return folderUtf8().c_str();
}

}  // namespace rt::tune
