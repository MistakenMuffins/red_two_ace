// The camera's keyboard keys (cam_keys.h).
#include "cam_keys.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <vector>

#include "ext.h"
#include "lang.h"
#include "mods.h"
#include "runtime.h"
#include "settings.h"

namespace rt::camkeys {
namespace {

constexpr const char* kFreeSection = "FREE CAM";
const ext::ViewKey kFree[FreeCount] = {
    {"freecam", kFreeSection, "toggle", "Free camera on / off (freecam mod)", "Left Ctrl + E"},
    {"freecam", kFreeSection, "free_cam", "Fly (WASD) on / off", "F"},
    {"freecam", kFreeSection, "panel", "Controls panel", "N"},
    {"freecam", kFreeSection, "frame_craft", "Frame the selected object (none: the craft)", "Keypad ."},
    {"freecam", kFreeSection, "game_cam", "Back to the game camera", "Home"},
    {"freecam", kFreeSection, "pause_world", "Pause the world", "Space"},
    {"freecam", kFreeSection, "smooth_down", "Less smoothing", "["},
    {"freecam", kFreeSection, "smooth_up", "More smoothing", "]"},
    {"freecam", kFreeSection, "fly_forward", "Fly: forward", "W"},
    {"freecam", kFreeSection, "fly_back", "Fly: back", "S"},
    {"freecam", kFreeSection, "fly_left", "Fly: left", "A"},
    {"freecam", kFreeSection, "fly_right", "Fly: right", "D"},
    {"freecam", kFreeSection, "fly_up", "Fly: up", "E"},
    {"freecam", kFreeSection, "fly_down", "Fly: down", "Q"},
    {"freecam", kFreeSection, "fly_faster", "Fly: faster (held)", "Left Shift"},
    {"freecam", kFreeSection, "fly_slower", "Fly: slower (held)", "Left Alt"},
    {"freecam", kFreeSection, "top_view", "Top view over the pointer", "T"},
    {"freecam", kFreeSection, "map_center", "Back to the map's middle", "Left Shift + C"},
};

enum Mod : unsigned { MCtrl = 1, MShift = 2, MAlt = 4 };
struct Combo {
    unsigned mods = 0;          // Ctrl / Shift / Alt in it
    std::vector<int> keys;      // the other keys, in order (normalized)
    bool valid = false;
};
struct Entry {
    ext::ViewKey info;
    std::string setting;  // its settings.ini key
    std::string text;
    Combo combo;
    bool own = false;          // one of the free cam's (kFree): its row and heading come from menus\text
    std::string shownLabel;    // (own) its row in the chosen language: changed only when the text changes,
    std::string shownSection;  // so the pointers description() / section() give stay put
};

std::mutex s_mu;
std::vector<Entry> s_keys;  // (s_mu) built at the first use, after every tool registered its keys

// the number row is the numpad, "." is numpad "."
int normalize(int sc) {
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return SDL_SCANCODE_KP_1 + (sc - SDL_SCANCODE_1);
    if (sc == SDL_SCANCODE_0) return SDL_SCANCODE_KP_0;
    if (sc == SDL_SCANCODE_PERIOD) return SDL_SCANCODE_KP_PERIOD;
    return sc;
}
unsigned modOf(int sc) {
    switch (sc) {
    case SDL_SCANCODE_LCTRL: case SDL_SCANCODE_RCTRL: return MCtrl;
    case SDL_SCANCODE_LSHIFT: case SDL_SCANCODE_RSHIFT: return MShift;
    case SDL_SCANCODE_LALT: case SDL_SCANCODE_RALT: return MAlt;
    default: return 0;
    }
}

Combo parse(const std::string& s) {
    Combo c;
    if (s.empty()) return c;
    size_t start = 0;
    for (;;) {
        const size_t sep = s.find(" + ", start);
        std::string part = s.substr(start, sep == std::string::npos ? std::string::npos : sep - start);
        while (!part.empty() && part.back() == ' ') part.pop_back();
        while (!part.empty() && part.front() == ' ') part.erase(part.begin());
        if (!part.empty()) {
            const SDL_Scancode sc = SDL_GetScancodeFromName(part.c_str());
            if (sc == SDL_SCANCODE_UNKNOWN) return Combo{};
            if (const unsigned m = modOf(sc)) c.mods |= m;
            else if (const int n = normalize(sc); std::find(c.keys.begin(), c.keys.end(), n) == c.keys.end()) c.keys.push_back(n);
        }
        if (sep == std::string::npos) break;
        start = sep + 3;
    }
    c.valid = c.mods || !c.keys.empty();
    return c;
}

// The keys were kept in <user folder>\editor_keys.txt ("name<TAB>keys" lines) before they moved to settings.ini
// (2026-12-13): read once into the settings, then the file is renamed
void importOldFile() {
    const std::string dir = mods::userDir();
    const std::filesystem::path path = std::filesystem::path(std::u8string(dir.begin(), dir.end())) / "editor_keys.txt";
    std::ifstream f(path);
    if (!f) return;
    std::map<std::string, std::string> old;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        const size_t tab = line.find('\t');
        old[line.substr(0, tab)] = tab == std::string::npos ? "" : line.substr(tab + 1);
    }
    f.close();
    int n = 0;
    for (const Entry& e : s_keys)
        if (const auto it = old.find(e.info.name); it != old.end() && settings::extraValue(e.setting, "\x01") == "\x01")
            settings::setExtra(e.setting, it->second), n++;
    if (!settings::save()) return;  // (kept for the next start)
    std::error_code ec;
    std::filesystem::rename(path, path.string() + ".imported", ec);
    logf("camkeys", "%d keys from editor_keys.txt moved to settings.ini", n);
}

void loadLocked() {
    if (!s_keys.empty()) return;
    for (const ext::ViewKey& k : kFree) s_keys.push_back({k, std::string(k.group) + "_key_" + k.name, "", {}, true});
    for (int i = 0; i < ext::viewKeys.n; i++) {
        const ext::ViewKey& k = ext::viewKeys.fns[i];
        s_keys.push_back({k, std::string(k.group) + "_key_" + k.name, "", {}});
    }
    importOldFile();
    for (Entry& e : s_keys) {
        e.text = settings::extraValue(e.setting, e.info.keys);
        e.combo = parse(e.text);
        if (!e.text.empty() && !e.combo.valid) logf("camkeys", "%s: '%s' not understood", e.setting.c_str(), e.text.c_str());
    }
}
Entry* entry(int k) { return k >= 0 && k < int(s_keys.size()) ? &s_keys[size_t(k)] : nullptr; }

// the free cam's row / heading in the chosen language (CAMKEY_<NAME>, CAMKEY_SECTION_FREE_CAM); a tool's as it gave them
void keepText(std::string& shown, const std::string& now) {
    if (shown != now) shown = now;
}
std::string upperKey(const char* name) {
    std::string k = name;
    for (char& ch : k) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return k;
}
const char* shownLabel(Entry& e) {
    if (!e.own) return e.info.label;
    keepText(e.shownLabel, lang::text("CAMKEY_" + upperKey(e.info.name)));
    return e.shownLabel.c_str();
}
const char* shownSection(Entry& e) {
    if (!e.own) return e.info.section;
    keepText(e.shownSection, lang::text("CAMKEY_SECTION_FREE_CAM"));
    return e.shownSection.c_str();
}

unsigned modsNow(SDL_Keymod m) {
    return ((m & SDL_KMOD_CTRL) ? MCtrl : 0) | ((m & SDL_KMOD_SHIFT) ? MShift : 0) | ((m & SDL_KMOD_ALT) ? MAlt : 0);
}
bool down(const bool* ks, int sc) {
    if (!ks) return false;
    if (ks[sc]) return true;
    // (normalized: the number row and "." count too)
    if (sc >= SDL_SCANCODE_KP_1 && sc <= SDL_SCANCODE_KP_9) return ks[SDL_SCANCODE_1 + (sc - SDL_SCANCODE_KP_1)];
    if (sc == SDL_SCANCODE_KP_0) return ks[SDL_SCANCODE_0];
    if (sc == SDL_SCANCODE_KP_PERIOD) return ks[SDL_SCANCODE_PERIOD];
    return false;
}
bool modDown(const bool* ks, unsigned m) {
    if (!ks) return false;
    if ((m & MCtrl) && !ks[SDL_SCANCODE_LCTRL] && !ks[SDL_SCANCODE_RCTRL]) return false;
    if ((m & MShift) && !ks[SDL_SCANCODE_LSHIFT] && !ks[SDL_SCANCODE_RSHIFT]) return false;
    if ((m & MAlt) && !ks[SDL_SCANCODE_LALT] && !ks[SDL_SCANCODE_RALT]) return false;
    return true;
}

}  // namespace

int count() {
    std::lock_guard lk(s_mu);
    loadLocked();
    return int(s_keys.size());
}
int find(const char* n) {
    std::lock_guard lk(s_mu);
    loadLocked();
    for (size_t i = 0; i < s_keys.size(); i++)
        if (!strcmp(s_keys[i].info.name, n)) return int(i);
    return -1;
}
const char* name(int k) {
    std::lock_guard lk(s_mu);
    loadLocked();
    const Entry* e = entry(k);
    return e ? e->info.name : "";
}
const char* description(int k) {
    std::lock_guard lk(s_mu);
    loadLocked();
    Entry* e = entry(k);
    return e ? shownLabel(*e) : "";
}
const char* section(int k) {
    std::lock_guard lk(s_mu);
    loadLocked();
    Entry* e = entry(k);
    return e ? shownSection(*e) : "";
}
std::string keys(int k) {
    std::lock_guard lk(s_mu);
    loadLocked();
    const Entry* e = entry(k);
    return e ? e->text : "";
}
std::string label(int k) {
    Combo c;
    {
        std::lock_guard lk(s_mu);
        loadLocked();
        const Entry* e = entry(k);
        if (!e) return "-";
        c = e->combo;
    }
    if (!c.valid) return "-";
    std::string out;
    auto add = [&](const char* t) { out += (out.empty() ? "" : " + ") + std::string(t); };
    if (c.mods & MCtrl) add("Ctrl");
    if (c.mods & MShift) add("Shift");
    if (c.mods & MAlt) add("Alt");
    for (int key : c.keys) add(SDL_GetScancodeName(SDL_Scancode(key)));
    return out;
}
std::string labelUpper(int k) {
    std::string t = label(k);
    for (char& ch : t) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    return t;
}

void set(int k, const std::string& text) {
    std::lock_guard lk(s_mu);
    loadLocked();
    Entry* e = entry(k);
    if (!e) return;
    e->text = text;
    e->combo = parse(text);
    settings::setExtra(e->setting, text);
    settings::save();
    logf("camkeys", "%s = '%s'", e->setting.c_str(), text.c_str());
}
void clear(int k) { set(k, ""); }

void resetDefaults(const char* sec) {
    std::lock_guard lk(s_mu);
    loadLocked();
    for (Entry& e : s_keys) {
        if (strcmp(e.info.section, sec) != 0 && strcmp(shownSection(e), sec) != 0) continue;  // (section()'s text too)
        e.text = e.info.keys, e.combo = parse(e.text);
        settings::setExtra(e.setting, e.text);
    }
    settings::save();
    logf("camkeys", "%s keys back to the defaults", sec);
}

bool pressed(int k, SDL_Scancode s, SDL_Keymod mods) {
    std::lock_guard lk(s_mu);
    loadLocked();
    const Entry* e = entry(k);
    if (!e || !e->combo.valid) return false;
    const Combo& c = e->combo;
    const unsigned now = modsNow(mods);
    if (c.keys.empty()) {  // modifiers alone (Left Shift): that modifier's own press
        const unsigned m = modOf(s);
        return m && (c.mods & m) && now == c.mods;
    }
    if (c.keys.back() != normalize(s) || now != c.mods) return false;
    if (c.keys.size() > 1) {
        const bool* ks = SDL_GetKeyboardState(nullptr);
        for (size_t i = 0; i + 1 < c.keys.size(); i++)
            if (!down(ks, c.keys[i])) return false;
    }
    return true;
}

bool held(int k, const bool* ks) {
    if (!ks) return false;
    std::lock_guard lk(s_mu);
    loadLocked();
    const Entry* e = entry(k);
    if (!e || !e->combo.valid || !modDown(ks, e->combo.mods)) return false;
    for (int key : e->combo.keys)
        if (!down(ks, key)) return false;
    return true;
}

}  // namespace rt::camkeys
