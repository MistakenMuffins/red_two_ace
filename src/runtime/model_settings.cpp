// Per-model settings files: see model_settings.h (API\research\custom-model-settings_working_feature\docs\MODEL-SETTINGS.md).
#include "model_settings.h"
#include "lua_core.h"
#include "weapon_models.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <iterator>
#include <mutex>
#include <vector>

namespace rt::msettings {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;

std::mutex s_mu;
std::map<std::string, json> s_files;
unsigned s_gen = 1;

std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}
std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}
// "imperial_building_round" -> "Imperial Building Round"
std::string prettyName(const std::string& model) {
    std::string out;
    bool up = true;
    for (char ch : model) {
        if (ch == '_' || ch == '-' || ch == ' ') {
            if (!out.empty() && out.back() != ' ') out += ' ';
            up = true;
            continue;
        }
        out += up ? char(std::toupper(static_cast<unsigned char>(ch))) : ch;
        up = false;
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return out;
}
// a key by its name in any case ("destroyable", "Destroyable"); "Destructible" is taken for "Destroyable"
const json* field(const json& j, const char* key, const char* alias = nullptr) {
    if (!j.is_object()) return nullptr;
    const std::string want = lower(key), alt = alias ? lower(alias) : std::string();
    for (auto it = j.begin(); it != j.end(); ++it) {
        const std::string k = lower(it.key());
        if (k == want || (!alt.empty() && k == alt)) return &it.value();
    }
    return nullptr;
}
double number(const json* v, double def, double lo, double hi) {
    double d = def;
    if (v && v->is_number()) d = v->get<double>();
    else if (v && v->is_string()) {
        const std::string s = v->get<std::string>();
        char* end = nullptr;
        const double x = std::strtod(s.c_str(), &end);
        if (end && end != s.c_str()) d = x;
    }
    return std::isfinite(d) ? std::clamp(d, lo, hi) : def;
}
std::string text(const json* v, const std::string& def) { return v && v->is_string() ? v->get<std::string>() : def; }
// [r, g, b] 0 - 1 (or 0 - 255: any part over 1), or "#rrggbb"
void colour(const json* v, float rgb[3]) {
    if (!v) return;
    if (v->is_string()) {
        std::string s = v->get<std::string>();
        if (!s.empty() && s[0] == '#') s.erase(0, 1);
        if (s.size() != 6) return;
        const long x = std::strtol(s.c_str(), nullptr, 16);
        for (int k = 0; k < 3; k++) rgb[k] = float((x >> (16 - 8 * k)) & 0xFF) / 255.f;
        return;
    }
    if (!v->is_array() || v->size() != 3) return;
    float c[3];
    bool big = false;
    for (size_t k = 0; k < 3; k++) {
        if (!(*v)[k].is_number()) return;
        c[k] = (*v)[k].get<float>();
        if (!std::isfinite(c[k])) return;
        big = big || c[k] > 1.f;
    }
    for (int k = 0; k < 3; k++) rgb[k] = std::clamp(big ? c[k] / 255.f : c[k], 0.f, 1.f);
}
}  // namespace

bool yes(const json& v, bool def) {
    if (v.is_boolean()) return v.get<bool>();
    if (v.is_number()) return v.get<double>() != 0;
    if (v.is_string()) {
        const std::string s = lower(v.get<std::string>());
        if (s == "yes" || s == "y" || s == "on" || s == "true" || s == "1") return true;
        if (s == "no" || s == "n" || s == "off" || s == "false" || s == "0") return false;
    }
    return def;
}

void setFiles(std::map<std::string, json>&& files) {
    std::lock_guard lk(s_mu);
    if (files != s_files) s_gen++;
    s_files = std::move(files);
}

unsigned generation() {
    std::lock_guard lk(s_mu);
    return s_gen;
}

json raw(const std::string& model) {
    std::lock_guard lk(s_mu);
    if (const auto f = s_files.find(model); f != s_files.end()) return f->second;
    // (a settings file whose name differs from its .glb's only in case, tankDroid.json beside tankdroid.glb: the files
    // are found by name, as the folders give them, and Windows sees one name)
    const std::string want = lower(model);
    for (const auto& [name, j] : s_files)
        if (lower(name) == want) return j;
    return json::object();
}

namespace {
// the settings read from the file, once a file generation: get is asked every frame for every object (skin names,
// dead models), and reading them walks the json a key at a time
Settings read(const std::string& model);
std::map<std::string, Settings> s_read;
unsigned s_readGen = 0;
}  // namespace

Settings get(const std::string& model) {
    {
        std::lock_guard lk(s_mu);
        if (s_readGen != s_gen) s_read.clear(), s_readGen = s_gen;
        if (const auto r = s_read.find(model); r != s_read.end()) return r->second;
    }
    Settings s = read(model);
    std::lock_guard lk(s_mu);
    if (s_readGen == s_gen) s_read.emplace(model, s);
    return s;
}

namespace {
Settings read(const std::string& model) {
    Settings s;
    const json j = raw(model);
    s.fromFile = !j.empty();
    s.name = text(field(j, "Name"), "");
    if (s.name.empty()) s.name = prettyName(model);
    s.type = lower(text(field(j, "Type"), "building"));
    static const char* const kTypes[] = {"building", "light", "prop", "ship", "debris", "turret", "vehicle"};
    if (std::none_of(std::begin(kTypes), std::end(kTypes), [&](const char* t) { return s.type == t; })) s.type = "building";
    s.thumbnail = text(field(j, "Thumbnail"), "");
    // ("rl:" / "rs:" models, the game's own ships and rooms made from the disc (the Ship Editor's hangar room is one):
    // their own triangles unless a file says otherwise, so a room stays walkable inside)
    const bool gameModel = model.rfind("rl:", 0) == 0 || model.rfind("rs:", 0) == 0;
    const std::string col = lower(text(field(j, "Collision"), gameModel ? "mesh" : "auto"));
    s.collision = col == "box" || col == "cube" ? Collision::Box
                : col == "mesh" || col == "exact" ? Collision::Mesh
                : col == "none" || col == "no" || col == "off" ? Collision::None
                                                                : Collision::Auto;
    if (const json* v = field(j, "Collision"); v && v->is_boolean() && !v->get<bool>()) s.collision = Collision::None;
    if (const json* v = field(j, "Destroyable", "Destructible")) s.destroyable = yes(*v, false);
    s.health = number(field(j, "Health"), s.health, 1, 1e7);
    const std::string team = lower(text(field(j, "Team"), "any"));
    s.team = team == "rebel" || team == "1" ? 1 : team == "imperial" || team == "empire" || team == "2" ? 2 : 0;
    if (const json* v = field(j, "Team"); v && v->is_number_integer()) s.team = std::clamp(v->get<int>(), 0, 2);
    s.deadModel = text(field(j, "DeadModel"), "");
    s.deathEffect = text(field(j, "DeathEffect"), s.deathEffect);
    s.deathEffectScale = number(field(j, "DeathEffectScale"), 0, 0, 50);
    if (const json* v = field(j, "OutputsLight", "Light")) s.light = yes(*v, true);
    colour(field(j, "LightColour", "LightColor"), s.lightRgb);
    s.lightRadius = number(field(j, "LightRadius"), s.lightRadius, 1, 20000);
    s.lightBrightness = number(field(j, "LightBrightness"), s.lightBrightness, 0, 16);
    s.lightCone = number(field(j, "LightCone"), s.lightCone, 1, 89);
    s.glowSize = number(field(j, "GlowSize"), s.glowSize, 0.05, 50);
    return s;
}
}  // namespace

std::string thumbnailPath(const std::string& model) {
    const fs::path glb = wmodels::fileOf(model);
    if (glb.empty()) return "";
    const std::string t = get(model).thumbnail;
    const fs::path dir = glb.parent_path();
    // a .png beside the .glb by name, in any case (a file named in a settings file as "MiniGen_thumbnail" is found as
    // miniGen_thumbnail.png on any system)
    std::error_code ec;
    auto beside = [&](const std::string& file) -> std::string {
        if (fs::is_regular_file(dir / fs::path(std::u8string(file.begin(), file.end())), ec))
            return utf8Of(dir / fs::path(std::u8string(file.begin(), file.end())));
        const std::string want = lower(file);
        for (const auto& e : fs::directory_iterator(dir, ec))
            if (e.is_regular_file(ec) && lower(utf8Of(e.path().filename())) == want) return utf8Of(e.path());
        return "";
    };
    const std::string stem = utf8Of(glb.stem());
    if (t.empty()) {  // (none named: <name>.png, else <name>_thumbnail.png)
        if (std::string p = beside(stem + ".png"); !p.empty()) return p;
        return beside(stem + "_thumbnail.png");
    }
    const fs::path rel(std::u8string(t.begin(), t.end()));
    bool up = false;
    for (const fs::path& part : rel) up |= part == "..";
    if (rel.is_absolute() || rel.has_root_name() || rel.has_root_directory() || up) return "";  // (beside the .glb only)
    const std::string ext = lower(utf8Of(rel.extension()));
    if (ext.empty()) return beside(t + ".png");  // ("cargobox_thumbnail": the .png of that name)
    return ext == ".png" ? beside(t) : "";
}

json defaults(const std::string& model, bool light, const std::string& thumbnail) {
    return json{{"Name", prettyName(model)},
                {"Type", light ? "light" : "building"},
                {"Thumbnail", thumbnail},
                {"Collision", "auto"},
                {"Destroyable", "no"},
                {"Health", 500},
                {"Team", "any"},
                {"DeadModel", ""},
                {"DeathEffect", "building_explode"},
                {"DeathEffectScale", 0},
                {"OutputsLight", "yes"},
                {"LightColour", {1.0, 0.85, 0.6}},
                {"LightRadius", 400},
                {"LightBrightness", 1.5},
                {"LightCone", 40},
                {"GlowSize", 1}};
}

namespace {
// "_light" / "_glow" as a word in one of the .glb's node names (the markers, weapon_models.cpp markerKind): its JSON
// chunk alone is read
bool hasMarkers(const fs::path& glb) {
    std::ifstream f(glb, std::ios::binary);
    unsigned char h[20] = {};
    if (!f.read(reinterpret_cast<char*>(h), sizeof h) || std::string(reinterpret_cast<char*>(h), 4) != "glTF") return false;
    const uint32_t len = uint32_t(h[12]) | uint32_t(h[13]) << 8 | uint32_t(h[14]) << 16 | uint32_t(h[15]) << 24;
    if (std::string(reinterpret_cast<char*>(h + 16), 4) != "JSON" || len > (64u << 20)) return false;
    std::string text(len, '\0');
    if (!f.read(text.data(), len)) return false;
    const json j = json::parse(text, nullptr, false);
    if (!j.is_object() || !j.contains("nodes") || !j["nodes"].is_array()) return false;
    for (const json& n : j["nodes"]) {
        const std::string nm = lower(n.value("name", std::string()));
        for (const char* w : {"_light", "_glow"})
            for (size_t at = nm.find(w); at != std::string::npos; at = nm.find(w, at + 1)) {
                size_t after = at + std::strlen(w);
                if (after < nm.size() && nm[after] == 's') after++;  // ("_lights")
                if (after >= nm.size() || !std::isalpha(static_cast<unsigned char>(nm[after]))) return true;
            }
    }
    return false;
}
// a settings file: one key a line, in the given order, each value on one line ({ "LightColour": [1.0,0.85,0.6] })
bool writeFile(const fs::path& path, const nlohmann::ordered_json& j) {
    std::ofstream f(path, std::ios::binary);
    if (!f) return false;
    f << "{\n";
    size_t k = 0;
    for (auto it = j.begin(); it != j.end(); ++it, ++k)
        f << "    " << json(it.key()).dump() << ": " << it.value().dump() << (k + 1 < j.size() ? ",\n" : "\n");
    f << "}\n";
    return bool(f);
}
}  // namespace

int seed(const fs::path& dir) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return 0;
    int wrote = 0, added = 0;
    const char* order[] = {"Name", "Type", "Thumbnail", "Collision", "Destroyable", "Health", "Team", "DeadModel", "DeathEffect",
                           "DeathEffectScale", "OutputsLight", "LightColour", "LightRadius", "LightBrightness", "LightCone", "GlowSize"};
    for (const auto& e : fs::directory_iterator(dir, ec)) {
        if (!e.is_regular_file(ec) || lower(utf8Of(e.path().extension())) != ".glb") continue;
        const std::string name = utf8Of(e.path().stem());
        // (rubble models: their own file only when someone writes one)
        if (name.size() > 5 && lower(name).compare(name.size() - 5, 5, "_dead") == 0) continue;
        fs::path js = e.path(), png = e.path();
        js.replace_extension(".json");
        png.replace_extension(".png");
        const json d = defaults(name, hasMarkers(e.path()), fs::is_regular_file(png, ec) ? utf8Of(png.filename()) : std::string());
        if (!fs::exists(js, ec)) {  // (written in the order of the doc, not nlohmann's sorted order)
            nlohmann::ordered_json out;
            for (const char* k : order) out[k] = d[k];
            if (writeFile(js, out)) wrote++;
            continue;
        }
        // an existing file: only the keys added since (Type, Thumbnail) go in, after "Name"; everything else stays. A
        // file with comments or that isn't plain JSON is left as it is
        std::ifstream f(js, std::ios::binary);
        std::stringstream ss;
        ss << f.rdbuf();
        f.close();
        const nlohmann::ordered_json have = nlohmann::ordered_json::parse(ss.str(), nullptr, false);
        if (!have.is_object()) continue;
        const json plain = json::parse(ss.str(), nullptr, false);
        std::vector<const char*> missing;
        for (const char* k : {"Type", "Thumbnail"})
            if (!field(plain, k)) missing.push_back(k);
        if (missing.empty()) continue;
        nlohmann::ordered_json out;
        const auto addMissing = [&]() {
            for (const char* k : missing) out[k] = d[k];
            missing.clear();
        };
        if (!have.contains("Name")) addMissing();
        for (auto it = have.begin(); it != have.end(); ++it) {
            out[it.key()] = it.value();
            if (it.key() == "Name") addMissing();
        }
        if (writeFile(js, out)) added++;
    }
    if (wrote) rt::lua::log("models: wrote %d default model settings file(s) in %s", wrote, utf8Of(dir).c_str());
    if (added) rt::lua::log("models: added Type / Thumbnail to %d model settings file(s) in %s", added, utf8Of(dir).c_str());
    return wrote;
}
}  // namespace rt::msettings
