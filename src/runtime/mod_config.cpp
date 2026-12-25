// Mod settings: the mod.json "settings" list and <user folder>\mod_settings\<mod>.json (mod_config.h).
#include "mod_config.h"

#include "lang.h"
#include "mods.h"
#include "runtime.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>
#include <thread>

namespace rt::modconfig {
namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

bool readSmall(const fs::path& p, std::string& out, uintmax_t limit) {
    std::error_code ec;
    const uintmax_t size = fs::file_size(p, ec);
    if (ec || size > limit) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    std::ostringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

// --- the files' times ---------------------------------------------------------------------------
// Mods read their settings every frame, and one slow answer from the disk held the game up (365 ms, 2026-12-24).
// So stampOf answers from memory, and a thread of its own asks the disk about the known files once a second.
fs::file_time_type diskStamp(const fs::path& p) {
    std::error_code ec;
    const fs::file_time_type t = fs::last_write_time(p, ec);
    return ec ? fs::file_time_type{} : t;
}

struct Stamp {
    fs::file_time_type time{};
    uint64_t asked = 0;  // +1 on every stampNow: the watcher drops an older answer
};
struct Stamps {
    std::mutex mu;
    std::map<fs::path, Stamp> files;
    bool watching = false;
};
Stamps& stamps() {
    static Stamps* s = new Stamps;  // (never freed: the watcher runs until the program ends)
    return *s;
}

void watchStamps() {
    for (;;) {
        std::this_thread::sleep_for(std::chrono::seconds(1));
        std::map<fs::path, Stamp> known;
        {
            std::lock_guard lk(stamps().mu);
            known = stamps().files;
        }
        for (const auto& [p, was] : known) {
            const fs::file_time_type now = diskStamp(p);  // (not under the lock: the disk may take its time)
            if (now == was.time) continue;
            std::lock_guard lk(stamps().mu);
            if (Stamp& s = stamps().files[p]; s.asked == was.asked) s.time = now;
        }
    }
}

// the file's time on disk now (after reading or writing it)
fs::file_time_type stampNow(const fs::path& p) {
    const fs::file_time_type now = diskStamp(p);
    std::lock_guard lk(stamps().mu);
    Stamp& s = stamps().files[p];
    s.time = now;
    s.asked++;
    if (!stamps().watching) stamps().watching = true, std::thread(watchStamps).detach();
    return now;
}

// the file's time, at most about a second old; only a file not asked for before waits for the disk
fs::file_time_type stampOf(const fs::path& p) {
    {
        std::lock_guard lk(stamps().mu);
        if (const auto it = stamps().files.find(p); it != stamps().files.end()) return it->second.time;
    }
    return stampNow(p);
}

std::mutex s_mu;
std::atomic<uint64_t> s_generation{1};

// --- the schema ---------------------------------------------------------------------------------
struct SchemaEntry {
    fs::file_time_type stamp{};
    Schema schema;
};
std::map<std::string, SchemaEntry> s_schemas;  // by mod folder path (guarded by s_mu)
std::set<std::string> s_logged;                // problems already logged this session

bool goodKey(const std::string& k) {
    if (k.empty() || k.size() > 64) return false;
    return std::all_of(k.begin(), k.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
}

std::string str(const json& j, const char* key) {
    auto it = j.find(key);
    return it != j.end() && it->is_string() ? it->get<std::string>() : std::string();
}

// one mod.json entry; false + why when it makes no sense
bool parseOne(const json& j, Setting& s, std::string& why) {
    if (!j.is_object()) return why = "not an object {...}", false;
    const std::string type = str(j, "type");
    if (type == "bool" || type == "boolean" || type == "toggle") s.type = Type::Bool;
    else if (type == "choice" || type == "enum" || type == "list") s.type = Type::Choice;
    else if (type == "number" || type == "int" || type == "integer" || type == "slider") s.type = Type::Number;
    else if (type == "text" || type == "string") s.type = Type::Text;
    else if (type == "heading" || type == "header") s.type = Type::Heading;
    else return why = "type \"" + type + "\" is not bool, choice, number, text or heading", false;
    s.key = str(j, "key");
    s.label = str(j, "label");
    s.help = str(j, "help");
    if (s.help.empty()) s.help = str(j, "description");
    if (s.type == Type::Heading) {
        if (s.label.empty()) return why = "a heading needs a label", false;
        return true;
    }
    if (!goodKey(s.key)) return why = "key \"" + s.key + "\": letters, digits and _ only, 1-64 of them", false;
    if (s.label.empty()) s.label = s.key;
    if (auto it = j.find("live"); it != j.end() && it->is_boolean()) s.live = it->get<bool>();
    json def = j.contains("default") ? j["default"] : json();
    switch (s.type) {
    case Type::Bool:
        if (def.is_null()) def = false;
        break;
    case Type::Choice: {
        auto it = j.find("choices");
        if (it == j.end() || !it->is_array() || it->empty()) return why = "a choice needs a \"choices\" list", false;
        for (const json& c : *it) {
            Choice ch;
            if (c.is_string() || c.is_number()) {
                ch.value = c;
                ch.label = c.is_string() ? c.get<std::string>() : c.dump();
            } else if (c.is_object() && c.contains("value") && (c["value"].is_string() || c["value"].is_number())) {
                ch.value = c["value"];
                ch.label = str(c, "label");
                if (ch.label.empty()) ch.label = ch.value.is_string() ? ch.value.get<std::string>() : ch.value.dump();
            } else {
                return why = "a choice is a string, a number or {\"value\": ..., \"label\": \"...\"}", false;
            }
            if (std::any_of(s.choices.begin(), s.choices.end(), [&](const Choice& o) { return o.value == ch.value; }))
                return why = "choice " + ch.value.dump() + " is there twice", false;
            s.choices.push_back(std::move(ch));
        }
        if (s.choices.size() > 64) return why = "more than 64 choices", false;
        if (def.is_null()) def = s.choices.front().value;
        break;
    }
    case Type::Number: {
        const auto num = [&](const char* k, double& out) {
            auto it = j.find(k);
            if (it == j.end()) return true;
            if (!it->is_number()) return false;
            out = it->get<double>();
            return std::isfinite(out);
        };
        s.min = 0;
        s.max = 100;
        s.step = 1;
        if (!num("min", s.min) || !num("max", s.max) || !num("step", s.step))
            return why = "min, max and step must be numbers", false;
        if (!(s.max > s.min)) return why = "max must be bigger than min", false;
        if (!(s.step > 0)) return why = "step must be bigger than 0", false;
        if ((s.max - s.min) / s.step > 100000) return why = "more than 100000 steps between min and max", false;
        s.unit = str(j, "unit");
        if (auto it = j.find("decimals"); it != j.end() && it->is_number_integer()) s.decimals = std::clamp(it->get<int>(), 0, 3);
        else {  // (from the step: 0.25 shows 2 digits)
            for (double st = s.step; s.decimals < 3 && std::fabs(st - std::round(st)) > 1e-9; st *= 10) s.decimals++;
        }
        if (def.is_null()) def = s.min;
        break;
    }
    case Type::Text:
        if (auto it = j.find("max_length"); it != j.end() && it->is_number_integer())
            s.maxLength = size_t(std::clamp<int64_t>(it->get<int64_t>(), 1, int64_t(kMaxText)));
        if (def.is_null()) def = "";
        break;
    case Type::Heading: break;
    }
    if (!fit(s, def)) return why = "the default " + def.dump() + " does not fit the entry", false;
    s.def = def;
    return true;
}

Schema parse(const std::string& text, const std::string& folder) {
    Schema out;
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) return out;  // (mod_list.cpp reports a bad mod.json)
    auto it = j.find("settings");
    if (it == j.end()) return out;
    if (!it->is_array()) {
        out.problems.push_back("\"settings\" must be a list [...]");
        return out;
    }
    std::set<std::string> keys;
    int n = 0, headings = 0;
    for (size_t i = 0; i < it->size(); i++) {
        Setting s;
        std::string why;
        const json& e = (*it)[i];
        // (every heading entry counts, even one left out: HEADING_<n> follows mod.json as written)
        if (const std::string type = str(e, "type"); type == "heading" || type == "header") s.heading = ++headings;
        const std::string name = e.is_object() && !str(e, "key").empty() ? str(e, "key") : "entry " + std::to_string(i + 1);
        if (!parseOne(e, s, why)) {
            out.problems.push_back(name + ": " + why);
            continue;
        }
        if (s.type != Type::Heading) {
            if (!keys.insert(s.key).second) {
                out.problems.push_back(name + ": key used twice");
                continue;
            }
            if (++n > kMaxSettings) {
                out.problems.push_back(name + ": more than " + std::to_string(kMaxSettings) + " settings");
                continue;
            }
        }
        out.settings.push_back(std::move(s));
    }
    for (const std::string& p : out.problems) {
        const std::string line = "mod " + folder + ": mod.json settings: " + p + " (left out)";
        if (s_logged.insert(line).second) logf("mods", "%s", line.c_str());
    }
    return out;
}

// --- the values ---------------------------------------------------------------------------------
struct Store {
    bool read = false;
    fs::file_time_type stamp{};
    json values = json::object();
};
std::map<std::string, Store> s_stores;  // by mod folder name (guarded by s_mu)

fs::path dirPath() { return pathOf(mods::userDir()) / "mod_settings"; }
fs::path filePath(const std::string& folder) { return dirPath() / pathOf(folder + ".json"); }

void readLocked(const std::string& folder, Store& st) {
    const fs::path p = filePath(folder);
    st.read = true;
    st.stamp = stampNow(p);
    st.values = json::object();
    std::string text;
    if (!readSmall(p, text, 256 * 1024)) return;  // (none yet: every value is the default)
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object() || !j.contains("values") || !j["values"].is_object()) {
        logf("mods", "%s: not a mod settings file (bad JSON?): the defaults are used", utf8Of(p).c_str());
        return;
    }
    st.values = j["values"];
}

// the mod's values, read again when the file changed (true: it did, after the first read)
Store& storeLocked(const std::string& folder, bool* reread = nullptr) {
    Store& st = s_stores[folder];
    if (!st.read) {
        readLocked(folder, st);
    } else if (stampOf(filePath(folder)) != st.stamp) {
        readLocked(folder, st);
        s_generation++;
        if (reread) *reread = true;
    }
    return st;
}

void writeLocked(const std::string& folder, Store& st) {
    std::error_code ec;
    const fs::path p = filePath(folder);
    if (st.values.empty()) {  // (all defaults: no file)
        fs::remove(p, ec);
        st.stamp = stampNow(p);
        return;
    }
    fs::create_directories(p.parent_path(), ec);
    const json j = {{"_about", "Settings of the Lua mod " + folder + " (the launcher's MODS page, Mod settings). Only values "
                                "that differ from the mod's defaults are here."},
                    {"version", 1},
                    {"values", st.values}};
    fs::path tmp = p;
    tmp += ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) {
            logf("mods", "cannot write %s", utf8Of(tmp).c_str());
            return;
        }
        f << j.dump(2) << "\n";
    }
    fs::rename(tmp, p, ec);
    if (ec) {
        fs::remove(p, ec);
        fs::rename(tmp, p, ec);
        if (ec) logf("mods", "cannot replace %s: %s", utf8Of(p).c_str(), ec.message().c_str());
    }
    st.stamp = stampNow(p);
}

std::string number(double v, int decimals) {
    char buf[64];
    snprintf(buf, sizeof buf, "%.*f", decimals, v);
    return buf;
}

}  // namespace

// ---- mod_config.h -------------------------------------------------------------------------------
int Schema::count() const {
    return int(std::count_if(settings.begin(), settings.end(), [](const Setting& s) { return s.type != Type::Heading; }));
}

Schema schema(const std::string& dir, const std::string& folder) {
    const fs::path p = pathOf(dir) / "mod.json";
    const fs::file_time_type stamp = stampOf(p);
    std::lock_guard lk(s_mu);
    auto it = s_schemas.find(dir);
    if (it != s_schemas.end() && it->second.stamp == stamp) return it->second.schema;
    SchemaEntry e;
    e.stamp = stamp;
    std::string text;
    if (stamp != fs::file_time_type{} && readSmall(p, text, 256 * 1024)) e.schema = parse(text, folder);
    s_schemas[dir] = e;
    return e.schema;
}

bool fit(const Setting& s, json& v) {
    switch (s.type) {
    case Type::Bool:
        if (v.is_boolean()) return true;
        if (v.is_number()) return v = v.get<double>() != 0, true;
        return false;
    case Type::Choice:
        for (const Choice& c : s.choices)
            if (c.value == v || (c.value.is_number() && v.is_number() && c.value.get<double>() == v.get<double>())) {
                v = c.value;
                return true;
            }
        return false;
    case Type::Number: {
        if (!v.is_number()) return false;
        double d = v.get<double>();
        if (!std::isfinite(d)) return false;
        d = std::clamp(d, s.min, s.max);
        d = s.min + std::round((d - s.min) / s.step) * s.step;  // (on a step)
        d = std::clamp(d, s.min, s.max);
        const bool whole = std::fabs(d - std::round(d)) < 1e-9 && std::fabs(s.step - std::round(s.step)) < 1e-9 &&
                           std::fabs(s.min - std::round(s.min)) < 1e-9;
        if (whole) v = int64_t(std::llround(d));
        else v = std::round(d * 1e6) / 1e6;  // (0.1 steps without 0.30000000000000004)
        return true;
    }
    case Type::Text: {
        if (!v.is_string()) return false;
        std::string t = v.get<std::string>();
        std::replace_if(t.begin(), t.end(), [](char c) { return c == '\n' || c == '\r' || c == '\t'; }, ' ');
        if (t.size() > s.maxLength) {
            size_t cut = s.maxLength;
            while (cut > 0 && (static_cast<unsigned char>(t[cut]) & 0xC0) == 0x80) cut--;  // (whole UTF-8 characters)
            t.resize(cut);
        }
        v = t;
        return true;
    }
    case Type::Heading: return false;
    }
    return false;
}

std::string label(const std::string& dir, const Setting& s) {
    if (s.type == Type::Heading) return lang::modText(dir, "HEADING_" + std::to_string(s.heading), s.label);
    return lang::modText(dir, "SETTING_" + s.key, s.label);
}

std::string help(const std::string& dir, const Setting& s) {
    if (s.type == Type::Heading || s.help.empty()) return s.help;
    return lang::modText(dir, "SETTING_" + s.key + "_HELP", s.help);
}

std::string choiceLabel(const std::string& dir, const Setting& s, const Choice& c) {
    const std::string value = c.value.is_string() ? c.value.get<std::string>() : c.value.dump();
    return lang::modText(dir, "SETTING_" + s.key + "_" + value, c.label);
}

std::string shown(const std::string& dir, const Setting& s, const json& v) {
    switch (s.type) {
    case Type::Bool: return v.is_boolean() && v.get<bool>() ? lang::text("ON") : lang::text("OFF");
    case Type::Choice:
        for (const Choice& c : s.choices)
            if (c.value == v) return choiceLabel(dir, s, c);
        return v.dump();
    case Type::Number: {
        const std::string n = v.is_number() ? number(v.get<double>(), s.decimals) : v.dump();
        return s.unit.empty() ? n : n + " " + s.unit;
    }
    case Type::Text: return v.is_string() ? v.get<std::string>() : v.dump();
    case Type::Heading: return {};
    }
    return {};
}

json value(const std::string& folder, const Setting& s) {
    if (s.type == Type::Heading) return json();
    std::lock_guard lk(s_mu);
    const Store& st = storeLocked(folder);
    auto it = st.values.find(s.key);
    if (it == st.values.end()) return s.def;
    json v = *it;
    return fit(s, v) ? v : s.def;
}

json values(const std::string& folder, const Schema& schema) {
    json out = json::object();
    for (const Setting& s : schema.settings)
        if (s.type != Type::Heading) out[s.key] = value(folder, s);
    return out;
}

bool set(const std::string& folder, const Setting& s, const json& v, std::string* why) {
    if (s.type == Type::Heading) {
        if (why) *why = "a heading has no value";
        return false;
    }
    json f = v;
    if (!fit(s, f)) {
        if (why) {
            switch (s.type) {
            case Type::Bool: *why = "wants true or false"; break;
            case Type::Choice: {
                std::string list;
                for (const Choice& c : s.choices) list += (list.empty() ? "" : ", ") + c.value.dump();
                *why = "wants one of " + list;
                break;
            }
            case Type::Number: *why = "wants a number"; break;
            default: *why = "wants a text"; break;
            }
        }
        return false;
    }
    std::lock_guard lk(s_mu);
    Store& st = storeLocked(folder);
    const auto it = st.values.find(s.key);
    const json old = it == st.values.end() ? s.def : *it;
    if (f == s.def) st.values.erase(s.key);
    else st.values[s.key] = f;
    writeLocked(folder, st);
    if (old != f) {
        s_generation++;
        logf("mods", "mod %s: setting %s = %s", folder.c_str(), s.key.c_str(), f.dump().c_str());
    }
    return true;
}

void reset(const std::string& folder) {
    std::lock_guard lk(s_mu);
    Store& st = storeLocked(folder);
    if (st.values.empty()) return;
    st.values = json::object();
    writeLocked(folder, st);
    s_generation++;
    logf("mods", "mod %s: settings back to the defaults", folder.c_str());
}

bool changed(const std::string& folder) {
    std::lock_guard lk(s_mu);
    return !storeLocked(folder).values.empty();
}

uint64_t generation() { return s_generation.load(); }

void poll(const std::vector<std::string>& folders) {
    std::lock_guard lk(s_mu);
    for (const std::string& f : folders) storeLocked(f);  // (bumps the generation when a file changed)
}

std::string fileOf(const std::string& folder) { return utf8Of(filePath(folder)); }

}  // namespace rt::modconfig
