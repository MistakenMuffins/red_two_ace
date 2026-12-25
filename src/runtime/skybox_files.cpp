// Skyboxes from files (skybox_files.h).
#include "skybox_files.h"
#include "game_addrs.h"

#include "gfx/gx_bridge.h"
#include "mod_list.h"
#include "runtime.h"
#include "savestate.h"
#include "sky.h"

#include <nlohmann/json.hpp>
#include <png.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace rt::skybox {
namespace fs = std::filesystem;

namespace {

const char* const kFaces[6] = {"px", "nx", "py", "ny", "pz", "nz"};

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}
bool readAll(const fs::path& p, std::string& out, size_t limit) {
    std::error_code ec;
    const auto n = fs::file_size(p, ec);
    if (ec || n > limit) return false;
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

// the six faces as GX RGBA8 textures (4x4 blocks: alpha/red, then green/blue)
struct Cube {
    u32 size = 0;
    std::array<std::vector<u8>, 6> face;
    std::array<u32, 6> texId{};  // (the game's thread, at the first draw)
};

bool loadFace(const fs::path& file, u32& size, std::vector<u8>& out, std::string& why) {
    std::string data;
    if (!readAll(file, data, 32u << 20)) {
        why = "cannot read it";
        return false;
    }
    png_image p{};
    p.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&p, data.data(), data.size())) {
        why = "not a PNG";
        return false;
    }
    p.format = PNG_FORMAT_RGBA;
    if (p.width != p.height || p.width < 4 || p.width > 1024 || (p.width & 3) || (size && p.width != size)) {
        why = "must be square, the same size as the other faces, a multiple of 4 and at most 1024";
        png_image_free(&p);
        return false;
    }
    const u32 n = size = p.width;
    std::vector<u8> rgba(PNG_IMAGE_SIZE(p));
    if (!png_image_finish_read(&p, nullptr, rgba.data(), 0, nullptr)) {
        why = "damaged PNG";
        png_image_free(&p);
        return false;
    }
    out.resize(size_t(n) * n * 4);
    u8* o = out.data();
    for (u32 by = 0; by < n; by += 4)
        for (u32 bx = 0; bx < n; bx += 4, o += 64)
            for (u32 k = 0; k < 16; k++) {
                const u8* s = &rgba[((size_t(by) + k / 4) * n + bx + k % 4) * 4];
                o[k * 2] = 0xFF;  // (the sky is opaque)
                o[k * 2 + 1] = s[0];
                o[32 + k * 2] = s[1];
                o[32 + k * 2 + 1] = s[2];
            }
    return true;
}

std::shared_ptr<Cube> loadCube(const std::string& id, const std::string& folder) {
    auto c = std::make_shared<Cube>();
    for (size_t i = 0; i < 6; i++) {
        std::string why;
        if (!loadFace(pathOf(folder) / (std::string(kFaces[i]) + ".png"), c->size, c->face[i], why)) {
            logf("sky", "skybox %s: %s.png: %s", id.c_str(), kFaces[i], why.c_str());
            return nullptr;
        }
    }
    return c;
}

// one sky's pictures: not asked for, being read, ready or failed
struct Slot {
    std::mutex mu;
    enum { Idle, Loading, Ready, Failed } state = Idle;
    std::shared_ptr<Cube> cube;
};

std::mutex s_mu;
std::vector<Entry> s_entries;                          // s_mu
struct Sky {
    std::string folder;  // where its pictures are
    std::shared_ptr<Slot> slot;
};
std::map<std::string, Sky> s_slots;                    // s_mu, by id
std::deque<std::shared_ptr<Slot>> s_recent;            // game thread: drawn, oldest first
constexpr size_t kKeep = 4;                            // skies kept in memory (24 MB each at 1024)

// game thread: `slot` is drawn now; the pictures of one not drawn for a while are freed
void used(const std::shared_ptr<Slot>& slot) {
    if (!s_recent.empty() && s_recent.back() == slot) return;
    std::erase(s_recent, slot);
    s_recent.push_back(slot);
    while (s_recent.size() > kKeep) {
        const auto old = s_recent.front();
        s_recent.pop_front();
        gfx::gpuDrain();  // (Aurora reads the bytes from its own thread)
        std::lock_guard lk(old->mu);
        old->cube.reset();
        old->state = Slot::Idle;
    }
}

bool drawCube(const std::string& id, const std::string& folder, const std::shared_ptr<Slot>& slot) {
    std::shared_ptr<Cube> cube;
    {
        std::lock_guard lk(slot->mu);
        if (slot->state == Slot::Idle) {
            slot->state = Slot::Loading;
            std::thread([id, folder, slot] {
                auto c = loadCube(id, folder);
                std::lock_guard lk2(slot->mu);
                slot->cube = std::move(c);
                slot->state = slot->cube ? Slot::Ready : Slot::Failed;
                if (slot->cube) logf("sky", "skybox %s read (%u px faces)", id.c_str(), slot->cube->size);
            }).detach();
        }
        if (slot->state != Slot::Ready) return false;  // (the game's own sky meanwhile)
        cube = slot->cube;
    }
    const u32 view = peekGuest32(gaddr::kViewPtr);
    if ((view & 3) || view < 0x7E000000u || view >= kGuestRamEnd) return false;
    const auto f = [&](u32 off) { return bflt(peekGuest32(view + off)); };
    gfx::SkyRequest r;
    // the view matrix's rotation rows (world -> camera: right, up, back)
    for (u32 row = 0; row < 3; row++)
        for (u32 col = 0; col < 3; col++) r.rot[row * 3 + col] = f(0x74 + row * 16 + col * 4);
    const float nearPlane = f(0x124), farPlane = f(0x128);
    if (!(farPlane > 1.f) || !std::isfinite(farPlane) || !std::isfinite(nearPlane)) return false;
    r.dist = std::max(farPlane * 0.3f, nearPlane * 4.f);
    r.size = cube->size;
    sky::horizon(r.meltRgb, r.meltAmount, r.meltTop);
    for (size_t i = 0; i < 6; i++) {
        if (!cube->texId[i]) cube->texId[i] = gfx::newTextureId();
        r.face[i] = cube->face[i].data();
        r.texId[i] = cube->texId[i];
    }
    used(slot);
    const u32 n = gfx::skyQueue(r);
    wr8(0xCC008000, 0x61);  // in order with the game's own commands (as hle_game.cpp's gatherBp)
    wr32(0xCC008000, 0x7E000000u | gfx::kSkyMagic | n);
    return true;
}

bool isSkyFolder(const fs::path& d) {
    std::error_code ec;
    for (const char* f : kFaces)
        if (!fs::is_regular_file(d / (std::string(f) + ".png"), ec)) return false;
    return true;
}

Entry readEntry(const fs::path& d) {
    Entry e;
    e.id = utf8Of(d.filename());
    for (char& ch : e.id) ch = char(std::tolower(u8(ch)));
    e.label = e.id;
    e.folder = utf8Of(d);
    std::error_code ec;
    if (fs::is_regular_file(d / "preview.png", ec)) e.preview = utf8Of(d / "preview.png");
    std::string text;
    if (!readAll(d / "sky.json", text, 1u << 20)) return e;
    const nlohmann::json j = nlohmann::json::parse(text, nullptr, false);
    if (!j.is_object()) return e;
    const auto str = [](const nlohmann::json& o, const char* k) {
        const auto it = o.find(k);
        return it != o.end() && it->is_string() ? it->get<std::string>() : std::string();
    };
    if (const std::string l = str(j, "label"); !l.empty()) e.label = l;
    if (const auto u = j.find("used_by"); u != j.end() && u->is_array())
        for (const auto& x : *u) {
            if (!x.is_object()) continue;
            std::string t = str(x, "level");
            if (const auto p = x.find("part"); p != x.end() && p->is_number_integer()) t += ", part " + std::to_string(p->get<int>() + 1);
            if (!t.empty()) e.usedBy += (e.usedBy.empty() ? "" : "; ") + t;
        }
    if (const auto u = j.find("layers"); u != j.end() && u->is_array())
        for (const auto& x : *u)
            if (x.is_object())
                if (const std::string m = str(x, "model"); !m.empty()) e.layers += (e.layers.empty() ? "" : ", ") + m;
    return e;
}

void scanFolder(const fs::path& root, std::vector<Entry>& out) {
    std::error_code ec;
    for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code ec2;
        if (!it->is_directory(ec2) || !isSkyFolder(it->path())) continue;
        Entry e = readEntry(it->path());
        if (std::none_of(out.begin(), out.end(), [&](const Entry& o) { return o.id == e.id; })) out.push_back(std::move(e));
    }
}

}  // namespace

void scan() {
    std::vector<Entry> found;
    std::vector<modlist::Folder> mods = modlist::folders();
    std::stable_partition(mods.begin(), mods.end(), [](const modlist::Folder& m) { return m.map; });  // (a level's own win)
    for (const modlist::Folder& m : mods)
        if (!m.replaced) scanFolder(m.dir / "assets" / "skyboxes", found);
    std::vector<std::pair<Entry, std::shared_ptr<Slot>>> fresh;
    std::vector<std::string> gone;  // (they came with a custom level's own mods)
    {
        std::lock_guard lk(s_mu);
        for (const Entry& e : found)
            if (Sky& s = s_slots[e.id]; !s.slot || s.folder != e.folder) {
                s = {e.folder, std::make_shared<Slot>()};
                fresh.emplace_back(e, s.slot);
            }
        for (const auto& [id, s] : s_slots)
            if (std::none_of(found.begin(), found.end(), [&](const Entry& e) { return e.id == id; })) gone.push_back(id);
        for (const std::string& id : gone) s_slots.erase(id);
        s_entries = std::move(found);
    }
    for (const std::string& id : gone) sky::remove(id);
    for (const auto& [e, slot] : fresh)
        sky::add(e.id, e.label, [id = e.id, folder = e.folder, sl = slot](Ctx&, u32, u32) { return drawCube(id, folder, sl); }, e.folder);
    if (!fresh.empty()) logf("sky", "%zu skyboxes found in mods", fresh.size());
}

std::vector<Entry> entries() {
    std::lock_guard lk(s_mu);
    return s_entries;
}

std::string nameOf(const std::string& s) {
    std::string t = s;
    while (!t.empty() && (t.back() == '/' || t.back() == '\\')) t.pop_back();
    const size_t i = t.find_last_of("/\\");
    return i == std::string::npos ? t : t.substr(i + 1);
}

}  // namespace rt::skybox
