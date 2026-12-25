// The installed Lua mods for the launcher's MODS page, and mods_disabled.txt (mod_list.h).
#include "mod_list.h"

#include "lang.h"
#include "mod_package.h"
#include "mods.h"
#include "runtime.h"

#include <SDL3/SDL_filesystem.h>
#include <aurora/imgui.h>
#include <nlohmann/json.hpp>
#include <png.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <mutex>
#include <set>
#include <sstream>

namespace rt::modlist {
namespace fs = std::filesystem;

namespace {

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// A whole file up to `limit` bytes, or false.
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

std::string trim(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    size_t i = 0;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) i++;
    return s.substr(i);
}

// the same mod folder name (Windows' folders don't tell capitals apart)
bool sameName(const std::string& a, const std::string& b) {
    return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), [](unsigned char x, unsigned char y) {
               return std::tolower(x) == std::tolower(y);
           });
}

std::mutex s_mu;
bool s_stateRead = false;
std::set<std::string> s_disabled;
struct StatusEntry {
    Status status = Status::NotStarted;
    std::string message;
};
std::map<std::string, StatusEntry> s_status;
bool s_luaStarted = false;
fs::path s_mapRoot;  // the running custom level's own mods folder (setMap)

// R2_MODS_DISABLED=<file> (a test switch, tools\bench.ps1 -ModsOff): the switched off mods read from that file instead,
// and the launcher's changes not saved (the player's own list stays as it is)
const char* testState() {
    const char* e = getenv("R2_MODS_DISABLED");
    return e && *e ? e : nullptr;
}
fs::path statePath() {
    if (const char* e = testState()) return pathOf(e);
    const std::string user = mods::userDir();
    return pathOf(user) / "mods_disabled.txt";
}

void readStateLocked() {
    s_disabled.clear();
    s_stateRead = true;
    std::string text;
    if (!readSmall(statePath(), text, 1 << 20)) return;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        line = trim(line);
        if (line.empty() || line[0] == '#') continue;
        s_disabled.insert(line);
    }
}

void writeStateLocked() {
    if (testState()) return;
    std::error_code ec;
    const fs::path p = statePath();
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) {
        logf("mods", "cannot write %s", utf8Of(p).c_str());
        return;
    }
    f << "# Lua mods switched off in the launcher's MODS page (one mod folder name per line).\n"
         "# Delete a line (or tick the mod in the launcher) to switch it on again.\n";
    for (const std::string& name : s_disabled) f << name << "\n";
}

// mod.json keys with a ModInfo field of their own (the rest of the string ones go to ModInfo::extra)
const std::set<std::string> kKnownKeys = {"name", "title", "id", "version", "author", "authors", "maker", "description",
                                          "game_version", "gameVersion", "game version", "api_version", "apiVersion",
                                          "dependencies", "needs", "developer", "type"};
// never taken from mod_defaults.json
const std::set<std::string> kNotDefaulted = {"name", "title", "id", "description", "dependencies", "needs", "developer", "type"};

// mod.json: the fields of the .r2mod plan (strings; a number or a list is taken too)
template <class Json>
std::string field(const Json& j, std::initializer_list<const char*> keys) {
    for (const char* k : keys) {
        auto it = j.find(k);
        if (it == j.end()) continue;
        if (it->is_string()) return it->template get<std::string>();
        if (it->is_number()) return it->dump();
        if (it->is_array()) {
            std::string out;
            for (const auto& v : *it)
                if (v.is_string()) out += (out.empty() ? "" : ", ") + v.template get<std::string>();
            return out;
        }
    }
    return {};
}

void readManifest(const fs::path& dir, ModInfo& m) {
    std::error_code ec;
    const fs::path p = dir / "mod.json";
    if (!fs::is_regular_file(p, ec)) return;
    m.hasManifest = true;
    std::string text;
    if (!readSmall(p, text, 256 * 1024)) {
        m.manifestError = lang::text("MODLIST_MANIFEST_UNREADABLE");
        return;
    }
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        m.manifestError = lang::text("MODLIST_MANIFEST_NOT_JSON");
        return;
    }
    if (std::string n = field(j, {"name", "title"}); !n.empty()) m.name = n;
    m.id = field(j, {"id"});
    m.version = field(j, {"version"});
    m.author = field(j, {"author", "authors", "maker"});
    m.description = field(j, {"description"});
    m.gameVersion = field(j, {"game_version", "gameVersion", "game version"});
    m.apiVersion = field(j, {"api_version", "apiVersion"});
    for (auto it = j.begin(); it != j.end(); ++it)
        if (!it.key().empty() && it.key()[0] != '_' && !kKnownKeys.count(it.key()) && (it->is_string() || it->is_number()))
            m.extra.emplace_back(it.key(), it->is_string() ? it->get<std::string>() : it->dump());
    if (auto it = j.find("dependencies"); it != j.end()) {
        if (it->is_array()) {
            for (const auto& v : *it)
                if (v.is_string()) m.dependencies.push_back(v.get<std::string>());
        } else if (it->is_object()) {  // {"name": "version"}
            for (auto d = it->begin(); d != it->end(); ++d) m.dependencies.push_back(d.key());
        }
    }
    if (auto it = j.find("developer"); it != j.end() && it->is_boolean()) m.developer = it->get<bool>();
    if (auto it = j.find("type"); it != j.end() && it->is_string()) m.missions = it->get<std::string>() == "missions";
    if (auto it = j.find("needs"); it != j.end()) {  // (other games: game_paths.h)
        if (it->is_string()) m.needs.push_back(it->get<std::string>());
        else if (it->is_array())
            for (const auto& v : *it)
                if (v.is_string()) m.needs.push_back(v.get<std::string>());
    }
}

// No description in mod.json: the "-- " comment lines at the top of the main file.
std::string headerComment(const fs::path& file) {
    std::string text;
    if (!readSmall(file, text, 1 << 20)) return {};
    std::istringstream in(text);
    std::string out;
    int lines = 0;
    for (std::string line; std::getline(in, line) && lines < 8;) {
        line = trim(line);
        if (line.empty()) {
            if (out.empty()) continue;
            break;
        }
        if (line.rfind("--", 0) != 0 || line.rfind("--[[", 0) == 0) break;
        line = trim(line.substr(2));
        while (!line.empty() && line[0] == '-') line = trim(line.substr(1));  // ("---" rules)
        if (line.empty()) continue;
        // (the old "rename the folder to _name to turn it off" hint: the MODS page has a check box now)
        if ((line.find("renam") != std::string::npos) && line.find("folder") != std::string::npos) continue;
        out += (out.empty() ? "" : " ") + line;
        lines++;
    }
    return out;
}

std::string mainFileOf(const fs::path& dir, const std::string& name) {
    std::error_code ec;
    for (const std::string& f : {std::string("mod.lua"), name + ".lua"})
        if (fs::is_regular_file(dir / pathOf(f), ec)) return f;
    return {};
}

// --- mod_defaults.json ------------------------------------------------------------------------
struct Defaults {
    fs::file_time_type stamp{};
    bool exists = false;
    std::vector<std::pair<std::string, std::string>> fields;  // in the file's order
};
std::map<std::string, Defaults> s_defaults;  // by file path (guarded by s_defMu)
std::mutex s_defMu;
std::set<std::string> s_logged;  // log lines already written this session (scan runs every 2 s)

void logOnce(const std::string& line) {
    {
        std::lock_guard lk(s_defMu);
        if (!s_logged.insert(line).second) return;
    }
    logf("mods", "%s", line.c_str());
}

// mod_defaults.json in `root`, read again when it changes
Defaults defaultsIn(const fs::path& root) {
    const fs::path p = root / "mod_defaults.json";
    const std::string key = utf8Of(p);
    std::error_code ec;
    const bool there = fs::is_regular_file(p, ec);
    const fs::file_time_type stamp = there ? fs::last_write_time(p, ec) : fs::file_time_type{};
    std::lock_guard lk(s_defMu);
    Defaults& d = s_defaults[key];
    if (d.exists == there && d.stamp == stamp && (there || d.fields.empty())) return d;
    d = {};
    d.stamp = stamp;
    d.exists = there;
    if (!there) return d;
    std::string text;
    if (!readSmall(p, text, 256 * 1024)) {
        logf("mods", "%s: cannot read it (or bigger than 256 KiB): no defaults", key.c_str());
        return d;
    }
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        logf("mods", "%s: not valid JSON: no defaults", key.c_str());
        return d;
    }
    std::string list;
    for (auto it = j.begin(); it != j.end(); ++it) {
        if (it.key().empty() || it.key()[0] == '_' || kNotDefaulted.count(it.key())) continue;
        std::string v;
        if (it->is_string()) v = it->get<std::string>();
        else if (it->is_number()) v = it->dump();
        else continue;
        d.fields.emplace_back(it.key(), v);
        list += (list.empty() ? "" : ", ") + it.key() + "=" + v;
    }
    logf("mods", "mod defaults read from %s: %s", key.c_str(), list.empty() ? "(no fields)" : list.c_str());
    return d;
}

// Fills what m's mod.json left out from the defaults of its root (else the other roots)
void applyDefaults(const fs::path& modRoot, ModInfo& m) {
    std::vector<fs::path> order{modRoot};
    for (const fs::path& r : roots())
        if (r != modRoot) order.push_back(r);
    for (const fs::path& r : order) {
        const Defaults d = defaultsIn(r);
        if (!d.exists) continue;
        m.defaultsFile = utf8Of(r / "mod_defaults.json");
        for (const auto& [k, v] : d.fields) {
            std::string* slot = nullptr;
            if (k == "version") slot = &m.version;
            else if (k == "author" || k == "authors" || k == "maker") slot = &m.author;
            else if (k == "game_version" || k == "gameVersion") slot = &m.gameVersion;
            else if (k == "api_version" || k == "apiVersion") slot = &m.apiVersion;
            if (slot) {
                if (!slot->empty()) continue;
                *slot = v;
            } else {
                if (std::any_of(m.extra.begin(), m.extra.end(), [&](const auto& e) { return e.first == k; })) continue;
                m.extra.emplace_back(k, v);
            }
            m.defaulted.push_back(k);
        }
        std::string list;
        for (const auto& k : m.defaulted) list += (list.empty() ? "" : ", ") + k;
        logOnce("mod " + m.folder + ": " + (list.empty() ? std::string("mod.json has every field, nothing taken from ")
                                                            : "from mod defaults (" + list + "): ") +
                m.defaultsFile);
        return;  // (the first file found)
    }
    logOnce("mod " + m.folder + ": no mod_defaults.json in any mods folder");
}

// .r2mod-install.json: the package a folder was installed from
void readMarker(const fs::path& dir, ModInfo& m) {
    std::string text;
    if (!readSmall(dir / modpkg::kMarkerFile, text, 1 << 20)) return;
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        m.package = lang::text("MODLIST_PACKAGE_DAMAGED");
        return;
    }
    m.package = field(j, {"package"});
    if (m.package.empty()) m.package = lang::text("MODLIST_PACKAGE_UNKNOWN");
    m.packageInstalled = field(j, {"installed"});
}

// --- thumbnails ---------------------------------------------------------------------------------
struct Thumb {
    fs::file_time_type stamp{};
    void* tex = nullptr;
    int w = 0, h = 0;
};
std::map<std::string, Thumb> s_thumbs;  // (menu thread only)

bool decodePng(const std::string& data, std::vector<uint8_t>& rgba, int& w, int& h) {
    png_image p{};
    p.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&p, data.data(), data.size())) return false;
    p.format = PNG_FORMAT_RGBA;
    if (p.width == 0 || p.height == 0 || p.width > 2048 || p.height > 2048) {
        png_image_free(&p);
        return false;
    }
    rgba.resize(PNG_IMAGE_SIZE(p));
    if (!png_image_finish_read(&p, nullptr, rgba.data(), 0, nullptr)) {
        png_image_free(&p);
        return false;
    }
    w = int(p.width);
    h = int(p.height);
    return true;
}

}  // namespace

// ---- mod_list.h ------------------------------------------------------------------------------
// <exe>\<sub>, then <user folder>\<sub> (when it is another folder)
std::vector<fs::path> rootsNamed(const char* sub) {
    std::vector<fs::path> out;
    if (const char* base = SDL_GetBasePath(); base && *base) out.push_back(pathOf(base) / sub);
    if (const std::string user = mods::userDir(); !user.empty()) {
        const fs::path p = pathOf(user) / sub;
        std::error_code ec;
        if (out.empty() || !fs::equivalent(p, out.front(), ec)) out.push_back(p);
    }
    return out;
}
// R2_MODS_DIR="<folder>;<folder>" (tests, tools\bench.ps1): only these mod folders, in place of the usual two
std::vector<fs::path> roots() {
    if (const char* e = getenv("R2_MODS_DIR"); e && *e) {
        std::vector<fs::path> out;
        std::string all = e;
        for (size_t at = 0; at <= all.size();) {
            const size_t end = std::min(all.find(';', at), all.size());
            if (end > at) out.push_back(pathOf(all.substr(at, end - at)));
            at = end + 1;
        }
        return out;
    }
    return rootsNamed("mods");
}
std::vector<fs::path> coreRoots() { return rootsNamed("leveleditor"); }

ModInfo read(const fs::path& dir, const std::string& folder, bool inUserFolder) {
    std::error_code ec;
    ModInfo m;
    m.folder = m.name = folder;
    m.mainFile = mainFileOf(dir, folder);
    m.dir = utf8Of(dir);
    m.inUserFolder = inUserFolder;
    readManifest(dir, m);
    if (!m.manifestError.empty()) logOnce("mod " + folder + ": " + m.manifestError);
    readMarker(dir, m);
    if (m.package.empty()) applyDefaults(dir.parent_path(), m);  // (a package's mod.json is complete)
    else logOnce("mod " + folder + ": installed from " + m.package + " at " + m.packageInstalled + " (no defaults applied)");
    if (m.description.empty() && !m.mainFile.empty()) m.description = headerComment(dir / pathOf(m.mainFile));
    if (fs::is_regular_file(dir / "thumbnail.png", ec)) m.thumbnail = utf8Of(dir / "thumbnail.png");
    return m;
}

// one mods folder's subfolders, by name
static std::vector<Folder> foldersIn(const fs::path& root, bool map) {
    std::vector<Folder> out;
    std::error_code ec;
    if (!fs::is_directory(root, ec)) return out;
    for (const auto& e : fs::directory_iterator(root, ec)) {
        if (!e.is_directory(ec)) continue;
        Folder f;
        f.name = utf8Of(e.path().filename());
        if (f.name.empty() || f.name[0] == '_' || f.name[0] == '.') continue;
        f.dir = e.path();
        f.mainFile = mainFileOf(f.dir, f.name);
        f.map = map;
        out.push_back(std::move(f));
    }
    std::sort(out.begin(), out.end(), [](const Folder& a, const Folder& b) { return a.name < b.name; });
    return out;
}

// the mods a custom level ships: folders with a script, but no built-in tool's name and no missions pack
static std::vector<Folder> mapFolders(const fs::path& root) {
    std::vector<Folder> out;
    if (root.empty()) return out;
    std::vector<Folder> core;
    for (const fs::path& r : coreRoots())
        for (Folder& f : foldersIn(r, false)) core.push_back(std::move(f));
    for (Folder& f : foldersIn(root, true)) {
        const char* why = f.mainFile.empty() ? "no mod.lua in it"
                          : std::any_of(core.begin(), core.end(), [&](const Folder& c) { return sameName(c.name, f.name); })
                              ? "a built-in tool has that name"
                          : read(f.dir, f.name).missions ? "a missions pack can't be inside a custom level"
                                                         : nullptr;
        if (why) logOnce("custom level mod " + utf8Of(f.dir) + ": skipped (" + why + ")");
        else out.push_back(std::move(f));
    }
    return out;
}

std::vector<Folder> folders() {
    std::vector<Folder> out;
    for (const fs::path& root : roots())
        for (Folder& f : foldersIn(root, false)) {
            const auto same = std::find_if(out.begin(), out.end(), [&](const Folder& o) { return o.name == f.name; });
            if (same == out.end()) out.push_back(std::move(f));
            else if (same->mainFile.empty() && !f.mainFile.empty()) *same = std::move(f);  // (an empty folder hides no mod)
            else logOnce("mod " + f.name + " in " + utf8Of(root) + ": a mod of that name was already found, skipped");
        }
    for (Folder& f : out) f.enabled = enabled(f.name);
    for (Folder& m : mapFolders(mapRoot())) {
        for (Folder& f : out)
            if (!f.map && sameName(f.name, m.name)) f.replaced = true;
        out.push_back(std::move(m));
    }
    return out;
}

bool setMap(const fs::path& levelDir) {
    const fs::path root = levelDir / "mods";
    if (levelDir.empty() || mapFolders(root).empty()) return false;
    std::lock_guard lk(s_mu);
    s_mapRoot = root;
    return true;
}
void clearMap() {
    std::lock_guard lk(s_mu);
    s_mapRoot.clear();
}
fs::path mapRoot() {
    std::lock_guard lk(s_mu);
    return s_mapRoot;
}

bool validName(const std::string& name) {
    return !name.empty() && name.size() <= 64 && name[0] != '_' && name[0] != '.' && name.back() != '.' && name.back() != ' ' &&
           std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20 || std::strchr("/\\:*?\"<>|", c); });
}

std::vector<MapMod> mapMods(const fs::path& levelDir, const std::vector<std::string>& named) {
    std::vector<Folder> mine;  // the player's mods folders
    for (const fs::path& root : roots())
        for (Folder& f : foldersIn(root, false))
            if (!f.mainFile.empty()) mine.push_back(std::move(f));
    const auto player = [&](const std::string& name) {
        const auto it = std::find_if(mine.begin(), mine.end(), [&](const Folder& f) { return sameName(f.name, name); });
        return it == mine.end() ? nullptr : &*it;
    };
    std::vector<MapMod> out;
    for (const Folder& f : mapFolders(levelDir.empty() ? fs::path() : levelDir / "mods")) {
        const ModInfo info = read(f.dir, f.name);
        MapMod m{f.name, info.name, info.version, MapMod::Map, "", false, f.dir};
        if (const Folder* p = player(f.name)) m.playerHas = true, m.playerVersion = read(p->dir, p->name).version;
        out.push_back(std::move(m));
    }
    for (const std::string& name : named) {
        if (std::any_of(out.begin(), out.end(), [&](const MapMod& m) { return sameName(m.folder, name); })) continue;
        MapMod m{name, name, "", MapMod::Missing, "", false, {}};
        if (const Folder* p = player(name)) {
            const ModInfo info = read(p->dir, p->name);
            m = {p->name, info.name, info.version, enabled(p->name) ? MapMod::Player : MapMod::Off, info.version, true, p->dir};
        }
        out.push_back(std::move(m));
    }
    return out;
}

std::string completeManifest(const fs::path& dir, const std::string& folder) {
    nlohmann::ordered_json j = nlohmann::ordered_json::object();
    std::error_code ec;
    if (fs::exists(dir / "mod.json", ec)) {
        std::string text;
        if (!readSmall(dir / "mod.json", text, 256 * 1024)) return {};
        j = nlohmann::ordered_json::parse(text, nullptr, false);
        if (j.is_discarded() || !j.is_object()) return {};
    }
    const ModInfo m = read(dir, folder);
    const auto fill = [&](const char* key, const std::string& now, const std::string& value) {
        if (now.empty() && !value.empty()) j[key] = value;
    };
    const auto has = [&](std::initializer_list<const char*> keys) { return field(j, keys); };
    fill("name", has({"name", "title"}), m.name);
    fill("id", has({"id"}), folder);
    fill("version", has({"version"}), m.version.empty() ? "1.0.0" : m.version);
    fill("author", has({"author", "authors", "maker"}), m.author);
    fill("description", has({"description"}), m.description);
    fill("game_version", has({"game_version", "gameVersion", "game version"}), m.gameVersion);
    fill("api_version", has({"api_version", "apiVersion"}), m.apiVersion);
    return j.dump(2, ' ', false, nlohmann::ordered_json::error_handler_t::replace) + "\n";
}

// Every mod folder in `rs`, in the loader's order (first root first, by name; a name already in
// `found` is left out).
static void scanRoots(const std::vector<fs::path>& rs, bool core, std::vector<ModInfo>& found) {
    const char* base = SDL_GetBasePath();
    const bool exeFirst = base && *base;  // (roots: red_two.exe's folder first when known)
    for (size_t r = 0; r < rs.size(); r++) {
        std::error_code ec;
        if (!fs::is_directory(rs[r], ec)) continue;
        std::vector<ModInfo> here;
        for (const auto& e : fs::directory_iterator(rs[r], ec)) {
            if (!e.is_directory(ec)) continue;
            const std::string name = utf8Of(e.path().filename());
            if (name.empty() || name[0] == '_' || name[0] == '.') continue;  // (the loader skips them too)
            if (mainFileOf(e.path(), name).empty()) continue;  // not a mod (the loader logs it)
            ModInfo m = read(e.path(), name, !(exeFirst && r == 0));
            m.core = core;
            here.push_back(std::move(m));
        }
        std::sort(here.begin(), here.end(), [](const ModInfo& a, const ModInfo& b) { return a.folder < b.folder; });
        for (auto& h : here)
            if (std::none_of(found.begin(), found.end(), [&](const ModInfo& f) { return f.folder == h.folder; }))
                found.push_back(std::move(h));
    }
}

// every mods\ folder the loader loads, missions packs included (always on)
static std::vector<ModInfo> scanMods() {
    modpkg::installPending();  // (.r2mod files dropped in a mods folder: unpacked first)
    std::vector<ModInfo> found;
    scanRoots(coreRoots(), true, found);  // (the built-in tools first: a mods\ folder named like one is
    const size_t core = found.size();     //  skipped by the loader, so the list leaves it out too)
    scanRoots(roots(), false, found);
    found.erase(found.begin(), found.begin() + std::ptrdiff_t(core));
    std::lock_guard lk(s_mu);
    if (!s_stateRead) readStateLocked();
    for (ModInfo& m : found) m.enabled = m.missions || !s_disabled.count(m.folder);
    return found;
}

std::vector<ModInfo> scan() {
    std::vector<ModInfo> found = scanMods();
    found.erase(std::remove_if(found.begin(), found.end(), [](const ModInfo& m) { return m.missions; }), found.end());
    return found;
}

std::vector<ModInfo> scanAll() {
    std::vector<ModInfo> found;
    scanRoots(coreRoots(), true, found);  // (always on)
    for (ModInfo& m : scanMods()) found.push_back(std::move(m));
    return found;
}

bool enabled(const std::string& folder) {
    std::lock_guard lk(s_mu);
    if (!s_stateRead) readStateLocked();
    return !s_disabled.count(folder);
}

void setEnabled(const std::string& folder, bool on) {
    std::lock_guard lk(s_mu);
    if (!s_stateRead) readStateLocked();
    if (on == !s_disabled.count(folder)) return;
    if (on) s_disabled.erase(folder);
    else s_disabled.insert(folder);
    writeStateLocked();
    logf("mods", "Lua mod %s switched %s (applies at the next launch or Ctrl+R)", folder.c_str(), on ? "on" : "off");
}

void reloadState() {
    std::lock_guard lk(s_mu);
    readStateLocked();
}

void beginLoad() {
    std::lock_guard lk(s_mu);
    s_status.clear();
    s_luaStarted = true;
}

void setStatus(const std::string& folder, Status s, const std::string& message) {
    std::lock_guard lk(s_mu);
    StatusEntry& e = s_status[folder];
    e.status = s;
    e.message = message;
}

Status status(const std::string& folder, std::string* message) {
    std::lock_guard lk(s_mu);
    auto it = s_status.find(folder);
    if (it == s_status.end()) return Status::NotStarted;
    if (message) *message = it->second.message;
    return it->second.status;
}

bool luaStarted() {
    std::lock_guard lk(s_mu);
    return s_luaStarted;
}

void* thumbnail(const std::string& path, int* w, int* h) {
    if (path.empty()) return nullptr;
    std::error_code ec;
    const fs::path p = pathOf(path);
    const fs::file_time_type stamp = fs::last_write_time(p, ec);
    if (ec) return nullptr;
    auto it = s_thumbs.find(path);
    if (it == s_thumbs.end() || it->second.stamp != stamp) {
        Thumb t;
        t.stamp = stamp;
        std::string data;
        std::vector<uint8_t> rgba;
        if (readSmall(p, data, 16u << 20) && decodePng(data, rgba, t.w, t.h))
            t.tex = reinterpret_cast<void*>(aurora_imgui_add_texture(uint32_t(t.w), uint32_t(t.h), rgba.data()));
        else
            logf("mods", "thumbnail %s: not a PNG this build can read (or bigger than 2048x2048)", path.c_str());
        it = s_thumbs.insert_or_assign(path, t).first;
    }
    if (w) *w = it->second.w;
    if (h) *h = it->second.h;
    return it->second.tex;
}

}  // namespace rt::modlist
