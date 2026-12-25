// Other games' files on the player's PC: see game_paths.h.
#include "game_paths.h"
#include "lang.h"


#include <cstdio>
#include <cstring>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>

#include "../common/disc_image.h"
#include "rs1_import.h"
#include "runtime.h"
#include "settings.h"

namespace rt::gamepaths {
namespace {

namespace fs = std::filesystem;

constexpr int kGames = int(Game::Count);

std::mutex s_mu;  // everything below
bool s_loaded = false;
std::string s_path[kGames];
// the last check of each path: checked once per path
std::string s_checkedPath[kGames], s_checkedWhy[kGames], s_checkedWhat[kGames];
bool s_checked[kGames] = {};

// the open Rebel Strike disc and its file table
std::unique_ptr<disc::Image> s_rs;
std::string s_rsPath;
struct DiscFile {
    uint64_t off, size;
};
std::map<std::string, DiscFile> s_rsFst;  // lower-case name -> where
std::vector<std::string> s_rsNames;       // the names as on the disc

std::string tidy(std::string p) {  // (a pasted "quoted path")
    while (!p.empty() && (p.back() == ' ' || p.back() == '"' || p.back() == '\r' || p.back() == '\n')) p.pop_back();
    while (!p.empty() && (p.front() == ' ' || p.front() == '"')) p.erase(p.begin());
    return p;
}

std::string lower(std::string s) {
    for (char& c : s) c = char(tolower(static_cast<unsigned char>(c)));
    return s;
}

uint32_t be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

void loadLocked() {
    if (s_loaded) return;
    s_loaded = true;
    const settings::Settings& s = settings::get();
    s_path[int(Game::RebelStrike)] = s.rsDiscPath;
    s_path[int(Game::Rs1)] = s.rs1Folder;
}

std::string checkRebelStrike(const std::string& path, std::string* what) {
    if (path.empty()) return lang::text("PATHS_RS_NONE");
    std::string err;
    const auto img = disc::open(path, err);
    if (!img) return lang::text("PATHS_RS_NOT_IMAGE", {err});
    uint8_t hdr[0x60] = {};
    if (!img->read(0, hdr, sizeof hdr)) return lang::text("PATHS_RS_SHORT");
    if (hdr[0x1C] != 0xC2 || hdr[0x1D] != 0x33 || hdr[0x1E] != 0x9F || hdr[0x1F] != 0x3D)
        return lang::text("PATHS_RS_NOT_GAMECUBE");
    const std::string gameId(reinterpret_cast<const char*>(hdr), 6);
    std::string name(reinterpret_cast<const char*>(hdr + 0x20), strnlen(reinterpret_cast<const char*>(hdr + 0x20), 0x40));
    while (!name.empty() && (name.back() == ' ' || uint8_t(name.back()) < 0x20)) name.pop_back();
    for (char& ch : name)
        if (uint8_t(ch) < 0x20 || uint8_t(ch) > 0x7E) ch = '?';
    if (what) {
        char size[32];
        snprintf(size, sizeof size, "%.2f GiB", double(img->size()) / double(1ull << 30));
        *what = lang::text("PATHS_RS_WHAT", {name.empty() ? lang::text("PATHS_A_DISC") : name, gameId, img->kind(), size});
    }
    if (gameId == "GLRE64") return {};
    if (gameId.compare(0, 3, "GLR") == 0)
        return lang::text("PATHS_RS_REGION", {gameId});
    if (gameId.compare(0, 3, "GSW") == 0) return lang::text("PATHS_RS_IS_RL");
    return lang::text("PATHS_RS_OTHER_GAME", {name.empty() ? lang::text("PATHS_ANOTHER_GAME") : name, gameId});
}

std::string checkRs1(const std::string& path, std::string* what) {
    std::string why;
    const std::string dir = rs1import::findData(path, why);
    if (dir.empty()) return why.empty() ? lang::text("PATHS_RS1_NONE") : why;
    if (what) *what = lang::text("PATHS_RS1_WHAT", {dir});
    return {};
}

// the Rebel Strike disc's file table (FST), read once per path
bool openRsLocked(std::string& why) {
    const std::string& p = s_path[int(Game::RebelStrike)];
    if (p.empty()) return why = "no Rebel Strike disc chosen (launcher GAME > Game paths)", false;
    if (s_rs && s_rsPath == p) return true;
    s_rs.reset();
    s_rsFst.clear();
    s_rsNames.clear();
    s_rsPath.clear();
    if (const std::string problem = checkRebelStrike(p, nullptr); !problem.empty()) return why = problem, false;
    std::string err;
    auto img = disc::open(p, err);
    if (!img) return why = err, false;
    uint8_t hdr[0x440];
    if (!img->read(0, hdr, sizeof hdr)) return why = "cannot read the disc header", false;
    const uint32_t fstOff = be32(hdr + 0x424), fstSize = be32(hdr + 0x428);
    if (fstSize < 12 || fstSize > (64u << 20) || uint64_t(fstOff) + fstSize > img->size())
        return why = "the disc's file table is damaged", false;
    std::vector<uint8_t> fst(fstSize);
    if (!img->read(fstOff, fst.data(), fstSize)) return why = "cannot read the disc's file table", false;
    const uint32_t count = be32(fst.data() + 8);
    if (count == 0 || uint64_t(count) * 12 > fstSize) return why = "the disc's file table is damaged", false;
    const char* names = reinterpret_cast<const char*>(fst.data() + count * 12);
    const size_t namesLen = fstSize - count * 12;
    const auto nameAt = [&](uint32_t off) -> std::string {
        if (off >= namesLen) return {};
        return std::string(names + off, strnlen(names + off, namesLen - off));
    };
    // folders: (end index, path) on a stack
    std::vector<std::pair<uint32_t, std::string>> dirs;
    for (uint32_t i = 1; i < count; i++) {
        while (!dirs.empty() && i >= dirs.back().first) dirs.pop_back();
        const uint8_t* e = fst.data() + i * 12;
        const bool isDir = e[0] != 0;
        const std::string name = nameAt(be32(e) & 0xFFFFFF);
        const std::string full = (dirs.empty() ? std::string() : dirs.back().second + "/") + name;
        if (isDir) {
            dirs.emplace_back(be32(e + 8), full);
            continue;
        }
        s_rsFst[lower(full)] = {be32(e + 4), be32(e + 8)};
        s_rsNames.push_back(full);
    }
    s_rs = std::move(img);
    s_rsPath = p;
    logf("gamepaths", "Rebel Strike disc opened: %s (%zu files)", p.c_str(), s_rsNames.size());
    return true;
}

const DiscFile* findRsLocked(const std::string& name) {
    std::string n = lower(name);
    for (char& c : n)
        if (c == '\\') c = '/';
    while (!n.empty() && n.front() == '/') n.erase(n.begin());
    const auto it = s_rsFst.find(n);
    return it == s_rsFst.end() ? nullptr : &it->second;
}

}  // namespace

const char* id(Game g) { return g == Game::RebelStrike ? "rebel_strike" : "rs1"; }
const char* title(Game g) { return g == Game::RebelStrike ? "Rebel Strike" : "Rogue Squadron 3D"; }

bool fromId(const std::string& name, Game& g) {
    const std::string n = lower(name);
    if (n == "rebel_strike" || n == "rs" || n == "rebelstrike") return g = Game::RebelStrike, true;
    if (n == "rs1" || n == "rogue_squadron_3d" || n == "rs3d") return g = Game::Rs1, true;
    return false;
}

std::string path(Game g) {
    std::lock_guard lk(s_mu);
    loadLocked();
    return s_path[int(g)];
}

std::string check(Game g, const std::string& p, std::string* what) {
    return g == Game::RebelStrike ? checkRebelStrike(tidy(p), what) : checkRs1(tidy(p), what);
}

bool available(Game g, std::string* why, std::string* what) {
    std::string p;
    {
        std::lock_guard lk(s_mu);
        loadLocked();
        const int i = int(g);
        if (s_checked[i] && s_checkedPath[i] == s_path[i]) {
            if (why) *why = s_checkedWhy[i];
            if (what) *what = s_checkedWhat[i];
            return s_checkedWhy[i].empty();
        }
        p = s_path[i];
    }
    std::string w;
    const std::string problem = check(g, p, &w);  // (outside the lock: opening an RVZ takes a moment)
    std::lock_guard lk(s_mu);
    const int i = int(g);
    s_checked[i] = true;
    s_checkedPath[i] = p;
    s_checkedWhy[i] = problem;
    s_checkedWhat[i] = problem.empty() ? w : std::string();
    if (why) *why = problem;
    if (what) *what = s_checkedWhat[i];
    return problem.empty();
}

bool set(Game g, const std::string& raw, std::string& why) {
    const std::string p = tidy(raw);
    std::string what;
    if (!p.empty()) {
        if (std::string problem = check(g, p, &what); !problem.empty()) {
            why = problem;
            logf("gamepaths", "%s refused: %s: %s", id(g), p.c_str(), problem.c_str());
            return false;
        }
    }
    std::lock_guard lk(s_mu);
    loadLocked();
    const int i = int(g);
    s_path[i] = p;
    s_checked[i] = true;
    s_checkedPath[i] = p;
    s_checkedWhy[i] = p.empty() ? std::string("not set") : std::string();
    s_checkedWhat[i] = what;
    if (g == Game::RebelStrike) {
        settings::get().rsDiscPath = p;
        s_rs.reset();  // (opened again from the new path when needed)
        s_rsPath.clear();
    } else {
        settings::get().rs1Folder = p;
    }
    settings::save();
    logf("gamepaths", "%s %s: %s", id(g), p.empty() ? "cleared" : "chosen", p.empty() ? "-" : what.c_str());
    return true;
}

std::string rs1DataDir(std::string& why) {
    const std::string p = path(Game::Rs1);
    if (p.empty()) return why = "no Rogue Squadron 3D folder chosen (launcher GAME > Game paths)", "";
    return rs1import::findData(p, why);
}

bool rsFiles(std::vector<std::string>& names, std::string& why) {
    std::lock_guard lk(s_mu);
    loadLocked();
    if (!openRsLocked(why)) return false;
    names = s_rsNames;
    return true;
}

bool rsFileSize(const std::string& name, uint64_t& size) {
    std::lock_guard lk(s_mu);
    loadLocked();
    std::string why;
    if (!openRsLocked(why)) return false;
    const DiscFile* f = findRsLocked(name);
    if (!f) return false;
    size = f->size;
    return true;
}

bool rsReadPart(const std::string& name, uint64_t off, uint32_t len, void* dst, std::string& why) {
    std::lock_guard lk(s_mu);
    loadLocked();
    if (!openRsLocked(why)) return false;
    const DiscFile* f = findRsLocked(name);
    if (!f) return why = name + " is not on the Rebel Strike disc", false;
    if (off > f->size || len > f->size - off) return why = "read past the end of " + name, false;
    if (!s_rs->read(f->off + off, dst, len)) return why = "cannot read " + name + " from the disc image", false;
    return true;
}

bool rsRead(const std::string& name, std::vector<uint8_t>& out, std::string& why) {
    uint64_t size = 0;
    if (!rsFileSize(name, size)) {
        std::lock_guard lk(s_mu);
        if (!openRsLocked(why)) return false;
        return why = name + " is not on the Rebel Strike disc", false;
    }
    if (size > (1ull << 31)) return why = name + " is too big to read at once", false;
    out.resize(size_t(size));
    return size == 0 || rsReadPart(name, 0, uint32_t(size), out.data(), why);
}

}  // namespace rt::gamepaths
