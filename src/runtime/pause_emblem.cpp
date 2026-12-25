// The pause menu's emblem: see pause_emblem.h.
#include "pause_emblem.h"

#include "control.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "level_assets.h"
#include "lua_core.h"
#include "native_model.h"
#include "runtime.h"
#include "weapon_models.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <set>

namespace rt::pauseemblem {
namespace {
constexpr gaddr::GameAddr kEmblem = gaddr::kPauseState + 0x134;  // the emblem's instance handle (PauseMenuOpen / Draw / Close)
constexpr u32 kEmblemFlags = 0x10080;                // as PauseMenuOpen sets them
constexpr const char* kResource = "pauseMenu";
constexpr const char* kTemplate = "RebelsymbolPause/RebelsymbolPause";
constexpr const char* kName = "aceload_pause_emblem";  // our package's model name (registered only while paused)

Emblem s_emblem;
std::string s_alias;                     // our pack while the menu is open
std::vector<u8> s_su, s_si, s_ge;        // RebelsymbolPause's files as on the disc (read once)
int s_movie = -1, s_rim = -1;            // their material numbers in s_si
float s_width = 0, s_height = 0;         // its size (its _ge's box)
std::set<std::string> s_logged;          // (one log line a model and problem)

void logOnce(const std::string& line) {
    if (s_logged.insert(line).second) rt::lua::log("pause emblem: %s", line.c_str());
}
u32 be32(const std::vector<u8>& b, size_t at) { return u32(b[at]) << 24 | u32(b[at + 1]) << 16 | u32(b[at + 2]) << 8 | b[at + 3]; }
float bef(const std::vector<u8>& b, size_t at) {
    const u32 v = be32(b, at);
    float f;
    std::memcpy(&f, &v, 4);
    return f;
}
std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

// RebelsymbolPause's node, materials and geometry header from the disc; false + why
bool readTemplate(std::string& why) {
    if (!s_ge.empty()) return true;
    s_su = assets::dataFile(kResource, std::string(kTemplate) + "_su");
    s_si = assets::dataFile(kResource, std::string(kTemplate) + "_si");
    std::vector<u8> ge = assets::dataFile(kResource, std::string(kTemplate) + "_ge");
    if (s_su.empty() || s_si.empty() || ge.size() < 0x34) return why = "data.dat \"pauseMenu\" has no RebelsymbolPause", false;
    // _si "ABME": count, materials of 0x110 bytes from +8 (name[16])
    const u32 n = s_si.size() >= 8 && std::memcmp(s_si.data(), "ABME", 4) == 0 ? be32(s_si, 4) : 0;
    for (u32 i = 0; i < n && 8 + (i + 1) * 0x110 <= s_si.size(); i++) {
        const std::string name = lower(std::string(reinterpret_cast<const char*>(&s_si[8 + i * 0x110]), strnlen(reinterpret_cast<const char*>(&s_si[8 + i * 0x110]), 16)));
        if (name == "redmovie") s_movie = int(i);
        else if (name == "egde") s_rim = int(i);
    }
    // its size: the _ge's AABB (+0x18: min xyz, max xyz)
    const u32 aabb = be32(ge, 0x18);
    if (s_movie < 0 || s_rim < 0 || aabb + 24 > ge.size()) return why = "RebelsymbolPause is not as expected (materials / box)", false;
    s_width = bef(ge, aabb + 12) - bef(ge, aabb), s_height = bef(ge, aabb + 16) - bef(ge, aabb + 4);
    s_ge = std::move(ge);
    return true;
}

// the model file as native parts, centred and scaled when fit; rim parts first, then the face (as the game's own)
bool makeGe(std::vector<u8>& ge, std::string& why) {
    std::vector<wmodels::MeshPart> mesh;
    if (!wmodels::meshParts(s_emblem.model, mesh, why)) return false;
    float mn[3] = {1e30f, 1e30f, 1e30f}, mx[3] = {-1e30f, -1e30f, -1e30f};
    for (const auto& p : mesh)
        for (size_t i = 0; i + 2 < p.pos.size(); i += 3)
            for (int k = 0; k < 3; k++) mn[k] = std::min(mn[k], p.pos[i + size_t(k)]), mx[k] = std::max(mx[k], p.pos[i + size_t(k)]);
    float scale = 1, centre[3] = {0, 0, 0};
    if (s_emblem.fit && mx[0] > mn[0] && mx[1] > mn[1]) {
        scale = std::min(s_width / (mx[0] - mn[0]), s_height / (mx[1] - mn[1]));
        for (int k = 0; k < 3; k++) centre[k] = (mn[k] + mx[k]) * 0.5f;
    }
    std::vector<native::Part> parts;
    for (auto& p : mesh) {
        const std::string m = lower(p.material);
        const bool movie = m == "movie" || m == "redmovie";
        native::Part n;
        n.material = u16(movie ? s_movie : s_rim);
        n.pos = std::move(p.pos);
        for (size_t i = 0; i < n.pos.size(); i++) n.pos[i] = (n.pos[i] - centre[i % 3]) * scale;
        n.nrm = std::move(p.nrm);
        if (movie) n.uv = std::move(p.uv);  // (the rim has no texture)
        n.idx = std::move(p.idx);
        parts.push_back(std::move(n));
    }
    std::stable_sort(parts.begin(), parts.end(), [](const native::Part& a, const native::Part& b) { return a.uv.size() < b.uv.size(); });
    return native::buildGe(s_ge, parts, ge, why);
}

// after the game's PauseMenuOpen
void opened(Ctx& c) {
    if (s_emblem.model.empty()) return;
    std::string why;
    std::vector<u8> ge;
    if (!readTemplate(why) || !makeGe(ge, why)) return logOnce(s_emblem.model + ": " + why + " (the game's emblem stays)");
    const std::string folder = std::string(kName) + "/" + kName;
    s_alias = assets::registerFiles(c, {{folder + "_su", s_su}, {folder + "_si", s_si}, {folder + "_ge", std::move(ge)}}, why);
    if (s_alias.empty()) return logOnce(s_emblem.model + ": " + why + " (the game's emblem stays)");
    const u32 name = control::guestScratch(c);  // (our model's name, above the call's frame)
    for (size_t i = 0; i <= std::strlen(kName); i++) wr8(name + u32(i), u8(kName[i]));
    const u32 h = control::guestCall(c, gfn::ModelCreate, name, 0);
    if (!h) {
        assets::dropPack(c, s_alias), s_alias.clear();
        return logOnce(s_emblem.model + ": ModelCreate made nothing (the game's emblem stays)");
    }
    control::guestCall(c, gfn::ModelSetFlags, h, kEmblemFlags, 0);
    control::guestCall(c, gfn::ModelPoseUpdateHandle, h);
    if (const u32 old = rd32(kEmblem)) control::guestCall(c, gfn::ModelFree, old);
    wr32(kEmblem, h);
    logOnce(s_emblem.model + " in place of the Rebel insignia");
}

// after the game's PauseMenuClose (it freed our model)
void closed(Ctx& c) {
    if (s_alias.empty()) return;
    assets::dropPack(c, s_alias);
    s_alias.clear();
}
}  // namespace

void set(const Emblem& e) { s_emblem = e; }
const Emblem& get() { return s_emblem; }

}  // namespace rt::pauseemblem

namespace rt {
// PauseMenuOpen 0x7FCDADEC (hle, hooks.txt): once on pause, no arguments
void hle_PauseMenuOpen(Ctx& c) {
    gfn::PauseMenuOpen_orig(c);
    pauseemblem::opened(c);
}
// PauseMenuClose 0x7FCDAFE0 (hle, hooks.txt): once on unpause, no arguments
void hle_PauseMenuClose(Ctx& c) {
    gfn::PauseMenuClose_orig(c);
    pauseemblem::closed(c);
}
}  // namespace rt
