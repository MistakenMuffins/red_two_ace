// Glow masks: finding them, matching them to the textures the game binds, glow.json, Lua glow.*
// (header: glow.h). The drawing is Aurora's (patch 0040: GX_AURORA_SET_GLOW per texture map).
#include "glow.h"
#include "../lua_core.h"

#include "bloom.h"

#include "../gfx_settings.h"
#include "../mod_list.h"
#include "../mods.h"
#include "../runtime.h"

#include <dolphin/gx/GXAurora.h>
#include <nlohmann/json.hpp>
#include <xxhash.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace rt::gfx::glow {
namespace {
namespace fs = std::filesystem;

constexpr float kDefaultGain = 1.5f;
constexpr float kMaxGain = 8.f;

// A texture as its replacement name gives it (the palette hash is left out: a mask fits every
// palette of that texture)
struct Key {
    u64 hash = 0;
    u32 fmt = 0, w = 0, h = 0;
    bool operator==(const Key&) const = default;
};
struct KeyHash {
    size_t operator()(const Key& k) const { return size_t(k.hash ^ (u64(k.fmt) << 48) ^ (u64(k.w) << 24) ^ k.h); }
};

struct Mask {
    u32 id = 0;          // Aurora's mask id
    std::string name;    // the texture's name (no "_glow", no extension)
    std::string path;    // the PNG (UTF-8)
    float gain = kDefaultGain;
    float r = 1, g = 1, b = 1;
};
struct Override {  // glow.set
    float gain = 1;
    float r = 1, g = 1, b = 1;
};

std::recursive_mutex s_mutex;
std::unordered_map<Key, Mask, KeyHash> s_masks;
std::unordered_map<Key, Override, KeyHash> s_overrides;
std::unordered_map<u32, std::pair<u32, Key>> s_hashCache;  // texture id -> (version, key)
u32 s_nextId = 1;  // never reused: a draw never meets a stale mask under an old id
bool s_loadedOnce = false;
std::unordered_map<std::string, u32> s_files;  // fileMask: PNG path -> id (registered again after each reload's clear)

std::string utf8(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}
fs::path u8path(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

// "tex1_<w>x<h>[_m]_<hash>[_<palette>]_<fmt>" (an optional "_glow" and extension are dropped)
std::optional<Key> parseName(std::string name) {
    name = lower(name);
    if (const size_t dot = name.rfind('.'); dot != std::string::npos && dot + 4 >= name.size()) name.resize(dot);
    if (name.size() > 5 && name.compare(name.size() - 5, 5, "_glow") == 0) name.resize(name.size() - 5);
    std::vector<std::string> parts;
    for (size_t at = 0;;) {
        const size_t n = name.find('_', at);
        parts.push_back(name.substr(at, n == std::string::npos ? std::string::npos : n - at));
        if (n == std::string::npos) break;
        at = n + 1;
    }
    if (parts.size() < 4 || parts[0] != "tex1") return std::nullopt;
    Key k;
    if (sscanf(parts[1].c_str(), "%ux%u", &k.w, &k.h) != 2) return std::nullopt;
    size_t i = 2;
    if (parts[i] == "m") i++;
    if (i + 2 > parts.size()) return std::nullopt;
    char* end = nullptr;
    k.hash = strtoull(parts[i].c_str(), &end, 16);
    if (parts[i].size() != 16 || !end || *end) return std::nullopt;
    k.fmt = u32(strtoul(parts.back().c_str(), &end, 10));
    if (parts.back().empty() || !end || *end) return std::nullopt;
    return k;
}

struct Strength {
    std::optional<float> gain;
    std::optional<std::array<float, 3>> color;
};

// glow.json: default_gain, then "<texture name>": { gain, color }
void readJson(const fs::path& file, float& defaultGain, std::unordered_map<Key, Strength, KeyHash>& out) {
    std::ifstream in(file, std::ios::binary);
    std::stringstream ss;
    ss << in.rdbuf();
    const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false, true);
    if (j.is_discarded() || !j.is_object()) {
        logf("glow", "%s: not valid JSON, left out", utf8(file).c_str());
        return;
    }
    for (const auto& [name, v] : j.items()) {
        if (name == "default_gain") {
            if (v.is_number()) defaultGain = std::clamp(v.get<float>(), 0.f, kMaxGain);
            continue;
        }
        if (!name.empty() && name[0] == '_') continue;  // comments
        const auto key = parseName(name);
        if (!key || !v.is_object()) {
            logf("glow", "%s: \"%s\" is not a texture name with { gain, color }, left out", utf8(file).c_str(), name.c_str());
            continue;
        }
        Strength& s = out[*key];
        if (const auto g = v.find("gain"); g != v.end() && g->is_number()) s.gain = std::clamp(g->get<float>(), 0.f, kMaxGain);
        if (const auto c = v.find("color"); c != v.end() && c->is_array() && c->size() == 3) {
            std::array<float, 3> rgb{};
            for (int i = 0; i < 3; i++) rgb[i] = (*c)[i].is_number() ? std::clamp((*c)[i].get<float>(), 0.f, 1.f) : 1.f;
            s.color = rgb;
        }
    }
}

// every *_glow.png and glow.json under `dir`
void scanFolder(const fs::path& dir, std::vector<std::pair<Key, std::pair<std::string, std::string>>>& masks,
                float& defaultGain, std::unordered_map<Key, Strength, KeyHash>& strengths) {
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) return;
    std::vector<std::pair<fs::path, int>> pending{{dir, 0}};
    while (!pending.empty()) {
        const auto [d, depth] = pending.back();
        pending.pop_back();
        for (fs::directory_iterator it(d, fs::directory_options::skip_permission_denied, ec), endIt; !ec && it != endIt;
             it.increment(ec)) {
            std::error_code tec;
            if (it->is_directory(tec)) {
                if (depth < 32) pending.emplace_back(it->path(), depth + 1);
                continue;
            }
            const std::string file = lower(utf8(it->path().filename()));
            if (file == "glow.json") {
                readJson(it->path(), defaultGain, strengths);
            } else if (file.size() > 9 && file.compare(file.size() - 9, 9, "_glow.png") == 0) {
                if (const auto key = parseName(file)) {
                    std::string name = utf8(it->path().stem());
                    name.resize(name.size() - 5);  // "_glow"
                    masks.push_back({*key, {name, utf8(it->path())}});
                } else {
                    logf("glow", "%s: not named like a texture (tex1_..._glow.png), left out", utf8(it->path()).c_str());
                }
            }
        }
    }
}

bool enabled() { return gfxsettings::glowMasks(); }

}  // namespace

void reload() {
    std::lock_guard lk(s_mutex);
    s_loadedOnce = true;
    s_masks.clear();
    s_hashCache.clear();
    AuroraGlowClearMasks();
    for (const auto& [path, id] : s_files) AuroraGlowRegisterMask(id, path.c_str());
    std::vector<std::pair<Key, std::pair<std::string, std::string>>> found;
    float defaultGain = kDefaultGain;
    std::unordered_map<Key, Strength, KeyHash> strengths;
    for (const mods::PackInfo& p : mods::loadedPacks()) scanFolder(u8path(p.path), found, defaultGain, strengths);
    for (const modlist::ModInfo& m : modlist::scanAll())
        if (m.enabled) scanFolder(u8path(m.dir) / "assets" / "glow", found, defaultGain, strengths);
    for (auto& [key, np] : found) {
        if (s_masks.count(key)) {
            logf("glow", "%s: a mask for that texture was already found, left out", np.second.c_str());
            continue;
        }
        Mask m;
        m.id = s_nextId++;
        m.name = np.first;
        m.path = np.second;
        m.gain = defaultGain;
        if (const auto it = strengths.find(key); it != strengths.end()) {
            if (it->second.gain) m.gain = *it->second.gain;
            if (it->second.color) {
                m.r = (*it->second.color)[0];
                m.g = (*it->second.color)[1];
                m.b = (*it->second.color)[2];
            }
        }
        AuroraGlowRegisterMask(m.id, m.path.c_str());
        s_masks.emplace(key, std::move(m));
    }
    logf("glow", "%zu glow mask(s)%s", s_masks.size(), s_masks.empty() || enabled() ? "" : " (off in graphics.json)");
}

bool any() {
    std::lock_guard lk(s_mutex);
    if (!s_loadedOnce && s_files.empty()) return false;  // (the first reload comes with Lua's start)
    return (!s_masks.empty() || !s_files.empty()) && enabled();
}

u32 fileMask(const std::string& path) {
    if (path.empty() || !enabled()) return 0;
    std::lock_guard lk(s_mutex);
    if (const auto it = s_files.find(path); it != s_files.end()) return it->second;
    const u32 id = s_nextId++;
    s_files.emplace(path, id);
    AuroraGlowRegisterMask(id, path.c_str());
    return id;
}

Bind lookup(u32 fmt, u32 w, u32 h, const u8* level0, u32 bytes, u32 id, u32 version) {
    std::lock_guard lk(s_mutex);
    if (s_masks.empty() || !level0 || !bytes) return {};
    Key key;
    const auto c = id ? s_hashCache.find(id) : s_hashCache.end();
    if (c != s_hashCache.end() && c->second.first == version) {
        key = c->second.second;
    } else {
        key = Key{XXH64(level0, bytes, 0), fmt, w, h};
        if (id) {
            if (s_hashCache.size() > 65536) s_hashCache.clear();
            s_hashCache[id] = {version, key};
        }
    }
    const auto it = s_masks.find(key);
    if (it == s_masks.end()) return {};
    const Mask& m = it->second;
    float gain = m.gain, r = m.r, g = m.g, b = m.b;
    if (const auto o = s_overrides.find(key); o != s_overrides.end()) {
        gain = o->second.gain;
        r = o->second.r;
        g = o->second.g;
        b = o->second.b;
    }
    gain *= float(gfxsettings::glowGain());
    if (gain <= 0) return {};
    return Bind{m.id, r * gain, g * gain, b * gain};
}

}  // namespace rt::gfx::glow

namespace rt::lua::glow {
namespace g = rt::gfx::glow;

void reset() {
    std::lock_guard lk(g::s_mutex);
    g::s_overrides.clear();
    rt::gfx::bloom::setStrength(-1);  // (glow.set_bloom's)
}

void bind(sol::state& lua) {
    g::reload();  // (mods switched on or off since: their assets\glow folders)
    sol::table t = lua.create_named_table("glow");
    // glow.set(texture, gain [, r, g, b]): this texture's glow strength (and tint) until glow.reset
    // or Lua reloads. False when no mask was found for it.
    t["set"] = [](const std::string& texture, double gain, sol::optional<double> r, sol::optional<double> gr,
                  sol::optional<double> b) {
        const auto key = g::parseName(texture);
        std::lock_guard lk(g::s_mutex);
        if (!key) return false;
        const auto m = g::s_masks.find(*key);
        if (m == g::s_masks.end()) return false;
        g::Override o{std::clamp(float(gain), 0.f, g::kMaxGain), m->second.r, m->second.g, m->second.b};
        if (r && gr && b) {
            o.r = std::clamp(float(*r), 0.f, 1.f);
            o.g = std::clamp(float(*gr), 0.f, 1.f);
            o.b = std::clamp(float(*b), 0.f, 1.f);
        }
        g::s_overrides[*key] = o;
        return true;
    };
    // glow.get(texture) -> { gain, r, g, b, mask } (what applies now) or nil
    t["get"] = [](const std::string& texture, sol::this_state ts) -> sol::object {
        sol::state_view lv(ts);
        const auto key = g::parseName(texture);
        std::lock_guard lk(g::s_mutex);
        if (!key) return sol::make_object(lv, sol::lua_nil);
        const auto m = g::s_masks.find(*key);
        if (m == g::s_masks.end()) return sol::make_object(lv, sol::lua_nil);
        float gain = m->second.gain, r = m->second.r, gg = m->second.g, b = m->second.b;
        if (const auto o = g::s_overrides.find(*key); o != g::s_overrides.end()) {
            gain = o->second.gain;
            r = o->second.r;
            gg = o->second.g;
            b = o->second.b;
        }
        sol::table out = lv.create_table();
        out["gain"] = gain;
        out["r"] = r;
        out["g"] = gg;
        out["b"] = b;
        out["mask"] = m->second.name + "_glow.png";
        return out;
    };
    // glow.reset([texture]): back to glow.json's strength (one texture, or all)
    t["reset"] = [](sol::optional<std::string> texture) {
        std::lock_guard lk(g::s_mutex);
        if (!texture) {
            g::s_overrides.clear();
            return;
        }
        if (const auto key = g::parseName(*texture)) g::s_overrides.erase(*key);
    };
    // glow.set_bloom([strength]) -> the bloom's strength now. With a value (0..8): that until Lua reloads;
    // a negative one goes back to graphics.json's bloom_strength
    ::rt::lua::getSet(t, "bloom", [](sol::optional<double> s) {
        if (s) rt::gfx::bloom::setStrength(*s);
        return double(rt::gfx::bloom::strength());
    });
    // glow.list() -> the texture names that have a mask
    t["list"] = [](sol::this_state ts) {
        sol::state_view lv(ts);
        std::lock_guard lk(g::s_mutex);
        std::vector<std::string> names;
        for (const auto& [key, m] : g::s_masks) names.push_back(m.name);
        std::sort(names.begin(), names.end());
        sol::table out = lv.create_table();
        for (size_t i = 0; i < names.size(); i++) out[i + 1] = names[i];
        return out;
    };
}

}  // namespace rt::lua::glow
