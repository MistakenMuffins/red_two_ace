// Sky objects (sky_objects.h).
#include "sky_objects.h"

#include "control.h"
#include "custom_level.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "gfx/gx_bridge.h"
#include "mod_list.h"
#include "runtime.h"
#include "savestate.h"

#include <png.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <vector>

namespace rt::skyobj {
namespace fs = std::filesystem;
using nlohmann::json;

namespace {

constexpr u32 kMaxPicture = 1024;     // pictures are scaled to a power of two up to this
constexpr int kLevelOwner = -2;       // owner of the level's own objects (level.json, or save = true)
constexpr float kDeg = 0.0174532925f;

// ---- pictures ----

struct Picture {
    std::shared_ptr<std::vector<u8>> gc;  // GX RGBA8 tiles, every mip level after the one before
    u32 w = 0, h = 0, levels = 0, id = 0;
};
std::map<std::string, std::shared_ptr<const Picture>> s_pictures;  // by full path (UTF-8)

fs::path pathOf(const std::string& utf8) { return fs::path(std::u8string(utf8.begin(), utf8.end())); }
std::string utf8Of(const fs::path& p) {
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

u32 potBelow(u32 v) {
    u32 p = 4;
    while (p * 2 <= v && p * 2 <= kMaxPicture) p *= 2;
    return p;
}

// a PNG file -> a power-of-two GX RGBA8 texture (bilinear scaled) with its mip levels down to 1 x 1, each the 2 x 2
// average of the one before (4 x 4 texel blocks: 32 bytes of AR pairs, then 32 of GB; levels under 4 padded), as
// weapon_models.cpp makes a model's. Alpha kept (a planet's round edge, a sun's glow).
std::shared_ptr<const Picture> loadPicture(const fs::path& file, std::string& why) {
    std::string data;
    {
        std::error_code ec;
        const auto n = fs::file_size(file, ec);
        if (ec) return why = "no such file", nullptr;
        if (n > (64u << 20)) return why = "too big (over 64 MB)", nullptr;
        std::ifstream f(file, std::ios::binary);
        if (!f) return why = "can't be read", nullptr;
        data.assign(std::istreambuf_iterator<char>(f), {});
    }
    png_image p{};
    p.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&p, data.data(), data.size())) return why = "not a PNG", nullptr;
    p.format = PNG_FORMAT_RGBA;
    const u32 w = p.width, h = p.height;
    if (w < 1 || h < 1 || w > 8192 || h > 8192) {
        png_image_free(&p);
        return why = "must be 1 to 8192 pixels each way", nullptr;
    }
    std::vector<u8> rgba(PNG_IMAGE_SIZE(p));
    if (!png_image_finish_read(&p, nullptr, rgba.data(), 0, nullptr)) {
        png_image_free(&p);
        return why = "damaged PNG", nullptr;
    }
    auto t = std::make_shared<Picture>();
    t->w = potBelow(w), t->h = potBelow(h);
    std::vector<u8> scaled(size_t(t->w) * t->h * 4);
    for (u32 y = 0; y < t->h; y++)
        for (u32 x = 0; x < t->w; x++) {
            const float fx = (float(x) + 0.5f) * float(w) / float(t->w) - 0.5f, fy = (float(y) + 0.5f) * float(h) / float(t->h) - 0.5f;
            const int x0 = std::clamp(int(std::floor(fx)), 0, int(w) - 1), y0 = std::clamp(int(std::floor(fy)), 0, int(h) - 1);
            const int x1 = std::min(x0 + 1, int(w) - 1), y1 = std::min(y0 + 1, int(h) - 1);
            const float ax = std::clamp(fx - float(x0), 0.f, 1.f), ay = std::clamp(fy - float(y0), 0.f, 1.f);
            for (int c = 0; c < 4; c++) {
                const auto at = [&](int xx, int yy) { return float(rgba[(size_t(yy) * w + size_t(xx)) * 4 + size_t(c)]); };
                const float v = (at(x0, y0) * (1 - ax) + at(x1, y0) * ax) * (1 - ay) + (at(x0, y1) * (1 - ax) + at(x1, y1) * ax) * ay;
                scaled[(size_t(y) * t->w + x) * 4 + size_t(c)] = u8(std::clamp(v + 0.5f, 0.f, 255.f));
            }
        }
    t->gc = std::make_shared<std::vector<u8>>();
    for (u32 lw = t->w, lh = t->h;; t->levels++) {
        for (u32 by = 0; by < lh; by += 4)
            for (u32 bx = 0; bx < lw; bx += 4) {
                u8 out[64];
                for (u32 k = 0; k < 16; k++) {
                    const u32 x = std::min(bx + (k & 3), lw - 1), y = std::min(by + (k >> 2), lh - 1);
                    const u8* px = scaled.data() + (size_t(y) * lw + x) * 4;
                    out[2 * k] = px[3], out[2 * k + 1] = px[0];
                    out[32 + 2 * k] = px[1], out[33 + 2 * k] = px[2];
                }
                t->gc->insert(t->gc->end(), out, out + 64);
            }
        if (lw == 1 && lh == 1) break;
        const u32 nw = std::max(1u, lw / 2), nh = std::max(1u, lh / 2);
        std::vector<u8> next(size_t(nw) * nh * 4);
        for (u32 y = 0; y < nh; y++)
            for (u32 x = 0; x < nw; x++)
                for (u32 c = 0; c < 4; c++) {
                    u32 sum = 0;
                    for (u32 k = 0; k < 4; k++)
                        sum += scaled[(size_t(std::min(y * 2 + (k >> 1), lh - 1)) * lw + std::min(x * 2 + (k & 1), lw - 1)) * 4 + c];
                    next[(size_t(y) * nw + x) * 4 + c] = u8((sum + 2) / 4);
                }
        scaled.swap(next), lw = nw, lh = nh;
    }
    t->levels++;
    t->id = gfx::newTextureId();
    return t;
}

fs::path pickFile(const std::string& pick);  // (below: the picture list)

// `rel` ("assets/moon.png") inside `dir` and nowhere else: false when it leaves it (an absolute path, "..")
bool inside(const fs::path& dir, const std::string& rel, fs::path& out) {
    if (dir.empty() || rel.empty()) return false;
    const fs::path r = pathOf(rel);
    if (r.is_absolute() || r.has_root_name() || r.has_root_directory()) return false;
    for (const fs::path& part : r)
        if (part == "..") return false;
    out = (dir / r).lexically_normal();
    return true;
}

// one picture file (cached by its full path)
std::shared_ptr<const Picture> pictureAt(const fs::path& file, const std::string& rel, std::string& why) {
    const std::string key = utf8Of(file);
    if (const auto it = s_pictures.find(key); it != s_pictures.end()) return it->second;
    auto pic = loadPicture(file, why);
    if (!pic) return why = rel + ": " + why, nullptr;
    logf("sky", "sky object picture %s read (%u x %u, %u levels)", key.c_str(), pic->w, pic->h, pic->levels);
    return s_pictures[key] = pic;
}
// the picture for `rel`: a pick from sky.get_pictures ("<source>|<path>"), else inside the first of `dirs` that has
// the file. found = its file
std::shared_ptr<const Picture> pictureFor(const std::string& rel, const std::vector<fs::path>& dirs, std::string& why, fs::path& found) {
    if (rel.find('|') != std::string::npos) {
        found = pickFile(rel);
        if (found.empty()) return why = rel + ": not in sky.get_pictures()", nullptr;
        return pictureAt(found, rel, why);
    }
    for (const fs::path& d : dirs) {
        fs::path file;
        if (!inside(d, rel, file)) continue;
        std::error_code ec;
        if (!fs::is_regular_file(file, ec)) continue;
        found = file;
        return pictureAt(file, rel, why);
    }
    why = rel.empty() ? std::string("no image given") : rel + ": not found (a path inside the level's or the mod's folder, no \"..\")";
    return nullptr;
}

// ---- the picture list (sky.get_pictures, the level editor's SKY > OBJECTS) ----
// Every *_sky.png in: the running custom level's folder, then every switched-on mod and built-in tool folder. A pick names one as "<source>|<path inside it>", source = "level" or the
// mod's folder name; its picture is copied into the level's own sky\ folder when the level is saved (levelJson).

constexpr int kScanDepth = 4;       // folders deep under each root
constexpr int kScanEntries = 4000;  // entries looked at per root at most (a big mod folder stays quick)

bool skyPng(const fs::path& p) {
    std::string n = utf8Of(p.filename());
    for (char& ch : n) ch = char(std::tolower(u8(ch)));
    return n.size() > 8 && n.compare(n.size() - 8, 8, "_sky.png") == 0;
}

struct Listed {
    std::string source, rel, file;  // file: the full path (UTF-8)
};
void scanPictures(const std::string& source, const fs::path& root, std::vector<Listed>& out) {
    std::error_code ec;
    if (root.empty() || !fs::is_directory(root, ec)) return;
    int seen = 0;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (++seen > kScanEntries) break;
        std::error_code ec2;
        const std::string name = utf8Of(it->path().filename());
        if (it->is_directory(ec2)) {
            if (it.depth() >= kScanDepth || name.empty() || name[0] == '.' || name == "_r2mod") it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec2) || !skyPng(it->path())) continue;
        out.push_back({source, it->path().lexically_relative(root).generic_string(), utf8Of(it->path())});
    }
}
std::vector<Listed> listPictures() {
    std::vector<Listed> out;
    const std::string lvl = level::currentDir();
    if (!lvl.empty()) scanPictures("level", pathOf(lvl), out);
    for (const modlist::ModInfo& m : modlist::scanAll()) {
        if (!m.enabled) continue;
        scanPictures(m.folder, pathOf(m.dir), out);
    }
    return out;
}
// a pick ("<source>|<rel>") -> its file, or empty when it names nothing there
fs::path pickFile(const std::string& pick) {
    const size_t bar = pick.find('|');
    if (bar == std::string::npos) return {};
    const std::string source = pick.substr(0, bar), rel = pick.substr(bar + 1);
    fs::path dir;
    if (source == "level") dir = pathOf(level::currentDir());
    else
        for (const modlist::ModInfo& m : modlist::scanAll())
            if (m.folder == source) dir = pathOf(m.dir);
    fs::path file;
    std::error_code ec;
    if (!inside(dir, rel, file) || !fs::is_regular_file(file, ec)) return {};
    return file;
}

// ---- the objects ----

struct Obj {
    int id = 0;
    int owner = kLevelOwner;  // the mod that added it (lua::currentMod), kLevelOwner: the level's own
    int generation = 0;       // (a mod's: the Lua state it was added in)
    std::string name, image;  // image: the path as given
    fs::path file;            // the picture's file (level save copies it into the level's sky\ folder)
    std::shared_ptr<const Picture> pic;
    float yaw = 0, pitch = 0, roll = 0;  // degrees: yaw 0 = toward -z, 90 = +x; pitch up; roll turns the picture
    float size = 10;                     // degrees across on screen (at parallax 0, or seen from the map's middle)
    float parallax = 0, distance = 100000;
    float rgb[3] = {1, 1, 1}, alpha = 1;
    bool additive = false, hidden = false;
    int order = 0;  // drawn lowest first (a moon over its planet: a higher order)
};
std::vector<Obj> s_objs;
int s_nextId = 1;
std::vector<fs::path> s_levelDirs;  // where the level's own pictures are (its folder)
bool s_loggedDraw = false;
float s_viewFwd[3] = {0, 0, -1};  // the last drawn view's forward (sky.get_view)

bool num(const json& j, const char* k, float& out, float lo, float hi) {
    const auto it = j.find(k);
    if (it == j.end()) return true;
    if (!it->is_number()) return false;
    const double v = it->get<double>();
    if (!std::isfinite(v)) return false;
    out = float(std::clamp(v, double(lo), double(hi)));
    return true;
}

bool colourOf(const json& v, float rgb[3]) {
    if (v.is_string()) {
        std::string s = v.get<std::string>();
        if (!s.empty() && s[0] == '#') s.erase(0, 1);
        if (s.size() != 6 || !std::all_of(s.begin(), s.end(), [](char ch) { return std::isxdigit(u8(ch)) != 0; })) return false;
        const unsigned long n = std::stoul(s, nullptr, 16);
        for (int c = 0; c < 3; c++) rgb[c] = float((n >> (16 - 8 * c)) & 255) / 255.f;
        return true;
    }
    if (v.is_array() && v.size() == 3 && std::all_of(v.begin(), v.end(), [](const json& x) { return x.is_number(); })) {
        for (int c = 0; c < 3; c++) rgb[c] = std::clamp(float(v[size_t(c)].get<double>()) / 255.f, 0.f, 4.f);
        return true;
    }
    return false;
}

std::string hexOf(const float rgb[3]) {
    char b[8];
    std::snprintf(b, sizeof b, "%02x%02x%02x", int(std::lround(std::clamp(rgb[0], 0.f, 1.f) * 255)),
                  int(std::lround(std::clamp(rgb[1], 0.f, 1.f) * 255)), int(std::lround(std::clamp(rgb[2], 0.f, 1.f) * 255)));
    return b;
}

// the fields in `j` (any left out: kept) onto o; the picture is read when "image" is there. "" done, else why not
std::string apply(const json& j, Obj& o, const std::vector<fs::path>& dirs) {
    if (!j.is_object()) return "needs a table of fields";
    if (!num(j, "yaw", o.yaw, -100000, 100000) || !num(j, "pitch", o.pitch, -90, 90) || !num(j, "roll", o.roll, -100000, 100000) ||
        !num(j, "size", o.size, 0.01f, 170) || !num(j, "parallax", o.parallax, 0, 1) || !num(j, "distance", o.distance, 100, 1e8f) ||
        !num(j, "alpha", o.alpha, 0, 1))
        return "yaw, pitch, roll, size, parallax, distance and alpha must be numbers";
    if (const auto it = j.find("order"); it != j.end()) {
        if (!it->is_number()) return "order must be a number";
        o.order = int(std::clamp(it->get<double>(), -1000.0, 1000.0));
    }
    for (const char* k : {"additive", "hidden"})
        if (const auto it = j.find(k); it != j.end()) {
            if (!it->is_boolean()) return std::string(k) + " must be true or false";
            (k[0] == 'a' ? o.additive : o.hidden) = it->get<bool>();
        }
    if (const auto it = j.find("colour"); it != j.end() && !colourOf(*it, o.rgb)) return "colour must be \"rrggbb\" or {r, g, b} (0-255)";
    if (const auto it = j.find("name"); it != j.end()) {
        if (!it->is_string()) return "name must be text";
        o.name = it->get<std::string>();
    }
    if (const auto it = j.find("image"); it != j.end()) {
        if (!it->is_string()) return "image must be a path";
        std::string why;
        fs::path file;
        auto pic = pictureFor(it->get<std::string>(), dirs, why, file);
        if (!pic) return why;
        o.image = it->get<std::string>(), o.pic = std::move(pic), o.file = std::move(file);
    }
    if (!o.pic) return "needs an image (a PNG in the level's or the mod's folder)";
    return "";
}

json toJson(const Obj& o, bool forSave) {
    json j = json::object();
    if (!forSave) j["id"] = o.id;
    if (!o.name.empty()) j["name"] = o.name;
    j["image"] = o.image;
    const auto r2 = [](float v) { return std::round(double(v) * 100.0) / 100.0; };
    j["yaw"] = r2(o.yaw), j["pitch"] = r2(o.pitch), j["size"] = r2(o.size);
    if (!forSave || o.roll != 0) j["roll"] = r2(o.roll);
    if (!forSave || o.parallax != 0) j["parallax"] = r2(o.parallax);
    if (!forSave || o.parallax != 0) j["distance"] = std::round(double(o.distance));
    if (!forSave || o.rgb[0] != 1 || o.rgb[1] != 1 || o.rgb[2] != 1) j["colour"] = hexOf(o.rgb);
    if (!forSave || o.alpha != 1) j["alpha"] = r2(o.alpha);
    if (!forSave || o.additive) j["additive"] = o.additive;
    if (!forSave || o.hidden) j["hidden"] = o.hidden;
    if (!forSave || o.order != 0) j["order"] = o.order;
    if (!forSave) j["level"] = o.owner == kLevelOwner;
    return j;
}

// a mod's objects from an older Lua state (Ctrl+R) go
void prune() {
    const int gen = lua::generation();
    std::erase_if(s_objs, [&](const Obj& o) { return o.owner != kLevelOwner && o.generation != gen; });
}

Obj* find(int id) {
    for (Obj& o : s_objs)
        if (o.id == id) return &o;
    return nullptr;
}

// a Lua table's fields as JSON (numbers, text, true / false, a colour table)
json fromLua(const sol::table& t) {
    json j = json::object();
    for (const auto& [k, v] : t) {
        if (!k.is<std::string>()) continue;
        const std::string key = k.as<std::string>();
        if (v.is<bool>()) j[key] = v.as<bool>();
        else if (v.get_type() == sol::type::number) j[key] = v.as<double>();
        else if (v.is<std::string>()) j[key] = v.as<std::string>();
        else if (v.is<sol::table>()) {
            json a = json::array();
            const sol::table s = v.as<sol::table>();
            for (size_t i = 1; i <= s.size(); i++) {
                const sol::object e = s[i];
                if (e.get_type() == sol::type::number) a.push_back(e.as<double>());
            }
            j[key] = a;
        }
    }
    return j;
}

std::vector<fs::path> luaDirs() {
    std::vector<fs::path> dirs;
    if (const std::string lvl = level::currentDir(); !lvl.empty()) dirs.push_back(pathOf(lvl));
    if (const fs::path m = lua::modDir(lua::currentMod()); !m.empty()) dirs.push_back(m);
    return dirs;
}

sol::object luaJson(sol::this_state ts, const json& j);  // (below)
sol::table luaTable(sol::this_state ts, const json& j) {
    sol::state_view lua(ts);
    sol::table t = lua.create_table();
    for (const auto& [k, v] : j.items()) t[k] = luaJson(ts, v);
    return t;
}
sol::object luaJson(sol::this_state ts, const json& v) {
    if (v.is_boolean()) return sol::make_object(ts, v.get<bool>());
    if (v.is_number_integer()) return sol::make_object(ts, v.get<long long>());
    if (v.is_number()) return sol::make_object(ts, v.get<double>());
    if (v.is_string()) return sol::make_object(ts, v.get<std::string>());
    if (v.is_object()) return luaTable(ts, v);
    return sol::make_object(ts, sol::lua_nil);
}

}  // namespace

void draw(Ctx& c) {
    prune();
    const u32 view = pk32(gaddr::kViewPtr);  // the view being drawn: eye +0x24, world -> camera +0x74, near +0x124, far +0x128
    if (!guestPtr(view)) return;
    const auto f = [&](u32 off) { return pkf(view + off); };
    float rot[9], eye[3];
    for (u32 row = 0; row < 3; row++)
        for (u32 col = 0; col < 3; col++) rot[row * 3 + col] = f(0x74 + row * 16 + col * 4);
    for (u32 i = 0; i < 3; i++) eye[i] = f(0x24 + i * 4);
    const float nearPlane = f(0x124), farPlane = f(0x128);
    if (!(farPlane > 1.f) || !std::isfinite(farPlane) || !std::isfinite(nearPlane) ||
        !std::all_of(std::begin(eye), std::end(eye), [](float v) { return std::isfinite(v); }))
        return;
    for (int i = 0; i < 3; i++) s_viewFwd[i] = -rot[6 + i];  // (the rows: right, up, back)
    if (s_objs.empty()) return;  // (after the view: sky.get_view must be right before the first object, BUGS-AND-FIXES 2.117)
    const float r0 = std::max(farPlane * 0.9f, nearPlane * 4.f);  // (in front of the game's sky layers at 0.925 x far)
    std::vector<const Obj*> list;
    for (const Obj& o : s_objs)
        if (!o.hidden && o.pic && o.alpha > 0.f) list.push_back(&o);
    std::stable_sort(list.begin(), list.end(), [](const Obj* a, const Obj* b) { return a->order < b->order; });
    bool fogOff = false;
    int drawn = 0;
    for (const Obj* o : list) {
        const float cy = std::cos(o->yaw * kDeg), sy = std::sin(o->yaw * kDeg), cp = std::cos(o->pitch * kDeg), sp = std::sin(o->pitch * kDeg);
        float v[3] = {sy * cp * o->distance, sp * o->distance, -cy * cp * o->distance};
        for (int i = 0; i < 3; i++) v[i] -= o->parallax * eye[i];
        const float len = std::max(std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]), 1.f);
        const float u[3] = {v[0] / len, v[1] / len, v[2] / len};
        const float radius = o->distance * std::tan(o->size * 0.5f * kDeg);  // (its size seen from the map's middle)
        const float half = r0 * std::tan(std::min(std::atan(radius / len), 80.f * kDeg));
        // upright: right = u x world up, up = right x u (straight up or down: right = +x); turned by roll
        float rt[3] = {-u[2], 0.f, u[0]};
        float rl = std::sqrt(rt[0] * rt[0] + rt[2] * rt[2]);
        if (rl < 1e-4f) rt[0] = 1, rt[2] = 0, rl = 1;
        for (float& x : rt) x /= rl;
        float up[3] = {rt[1] * u[2] - rt[2] * u[1], rt[2] * u[0] - rt[0] * u[2], rt[0] * u[1] - rt[1] * u[0]};
        const float cr = std::cos(o->roll * kDeg), sr = std::sin(o->roll * kDeg);
        float ax[3], ay[3];
        for (int i = 0; i < 3; i++) ax[i] = (cr * rt[i] + sr * up[i]) * half, ay[i] = (cr * up[i] - sr * rt[i]) * half;
        // camera space (rot only: the quad is round the eye)
        const auto cam = [&](const float w[3], float* out) {
            for (int r = 0; r < 3; r++) out[r] = rot[r * 3] * w[0] + rot[r * 3 + 1] * w[1] + rot[r * 3 + 2] * w[2];
        };
        float mid[3];
        const float centre[3] = {u[0] * r0, u[1] * r0, u[2] * r0};
        cam(centre, mid);
        if (mid[2] > half * 1.5f) continue;  // (behind the camera)
        gfx::MeshBatch b;
        b.tex = o->pic->gc, b.texW = o->pic->w, b.texH = o->pic->h, b.texId = o->pic->id, b.texLevels = o->pic->levels;
        b.fx = o->additive ? 2 : 1;
        u32 col = 0;
        for (int k = 0; k < 3; k++) col |= u32(std::clamp(o->rgb[k] * 255.f + 0.5f, 0.f, 255.f)) << (24 - 8 * k);
        col |= u32(std::clamp(o->alpha * 255.f + 0.5f, 0.f, 255.f));
        static constexpr float kCorner[6][2] = {{-1, 1}, {1, 1}, {1, -1}, {-1, 1}, {1, -1}, {-1, -1}};  // (x right, y up)
        for (const auto& k : kCorner) {
            float w[3], p[3];
            for (int i = 0; i < 3; i++) w[i] = centre[i] + ax[i] * k[0] + ay[i] * k[1];
            cam(w, p);
            b.xyz.insert(b.xyz.end(), {p[0], p[1], p[2]});
            b.rgba.push_back(col);
            b.st.push_back((k[0] + 1.f) * 0.5f);
            b.st.push_back((1.f - k[1]) * 0.5f);
        }
        if (!fogOff) {
            fogOff = true;  // (the sky has no fog: OBJsky::Draw turns it off first too)
            control::guestCall(c, [](Ctx&) {}, gfn::FogOff);
        }
        const u32 n = gfx::meshQueue(std::move(b));
        wr8(0xCC008000, 0x61);  // in order with the game's own commands (as weapon_models.cpp)
        wr32(0xCC008000, 0x7E000000u | gfx::kMeshMagic | n);
        drawn++;
    }
    if (fogOff) control::guestCall(c, [](Ctx& t) { t.f[1] = t.ps1[1] = 1.0; }, gfn::FogSetLevel);  // (as OBJsky::Draw ends)
    if (drawn && !s_loggedDraw) {
        s_loggedDraw = true;
        logf("sky", "sky objects drawn: %d of %zu (first \"%s\", far plane %.0f)", drawn, s_objs.size(), list.front()->image.c_str(),
             double(farPlane));
    }
}

void levelChanged() {
    if (!s_objs.empty()) logf("sky", "sky objects: %zu removed (a new level)", s_objs.size());
    s_objs.clear();
    s_levelDirs.clear();
    s_loggedDraw = false;
    // pictures no object uses any more (Aurora may still read them: drained first)
    if (!s_pictures.empty()) {
        gfx::gpuDrain();
        s_pictures.clear();
    }
}

void levelStart(const json& list, const std::string& dir) {
    std::erase_if(s_objs, [](const Obj& o) { return o.owner == kLevelOwner; });
    s_levelDirs = {pathOf(dir)};
    if (!list.is_array()) return;
    int made = 0;
    for (const json& e : list) {
        Obj o;
        const std::string why = apply(e, o, s_levelDirs);
        if (!why.empty()) {
            logf("sky", "level.json sky_objects[%d]: %s (left out)", made, why.c_str());
            continue;
        }
        o.id = s_nextId++;
        s_objs.push_back(std::move(o));
        made++;
    }
    if (made) logf("sky", "sky objects: %d from level.json", made);
}

// a picture from elsewhere -> <dir>\sky\<its name> (the same file there already: kept; another of that name: _2, _3...)
std::string copyIn(const fs::path& dir, const fs::path& from, fs::path& to) {
    std::error_code ec;
    const fs::path sky = dir / "sky";
    fs::create_directories(sky, ec);
    const std::string stem = utf8Of(from.stem()), ext = utf8Of(from.extension());
    for (int n = 1; n < 1000; n++) {
        to = sky / pathOf(n == 1 ? stem + ext : stem + "_" + std::to_string(n) + ext);
        if (!fs::exists(to, ec)) break;
        if (fs::file_size(to, ec) == fs::file_size(from, ec)) {  // (same size: the same picture if the bytes match)
            std::ifstream a(from, std::ios::binary), b(to, std::ios::binary);
            if (std::equal(std::istreambuf_iterator<char>(a), {}, std::istreambuf_iterator<char>(b), {})) return "";
        }
    }
    fs::copy_file(from, to, fs::copy_options::overwrite_existing, ec);
    return ec ? "can't copy " + utf8Of(from) + " to " + utf8Of(to) : std::string();
}

json levelJson(const std::string& dir) {
    const fs::path d = pathOf(dir);
    if (!dir.empty()) s_levelDirs = {d};  // (save as: the new folder)
    json a = json::array();
    for (Obj& o : s_objs) {
        if (o.owner != kLevelOwner) continue;
        if (!dir.empty() && !o.file.empty()) {  // the picture's path inside the level's folder; from elsewhere: copied in
            const fs::path rel = o.file.lexically_relative(d);
            const std::string r = rel.generic_string();
            if (!r.empty() && r.rfind("..", 0) != 0 && !rel.is_absolute()) {
                o.image = r;
            } else {
                fs::path to;
                if (const std::string why = copyIn(d, o.file, to); !why.empty()) {
                    logf("sky", "sky object %d: %s (kept as %s)", o.id, why.c_str(), o.image.c_str());
                } else {
                    logf("sky", "sky object %d: picture %s copied into the level as %s", o.id, utf8Of(o.file).c_str(), utf8Of(to).c_str());
                    o.file = to;
                    o.image = to.lexically_relative(d).generic_string();
                }
            }
        }
        a.push_back(toJson(o, true));
    }
    return a.empty() ? json() : a;
}

std::string picturePath(const std::string& pick) { return utf8Of(pickFile(pick)); }

void bind(sol::table& sky) {
    // sky.add_object{ image = "assets/moon.png", yaw, pitch, size, roll, parallax, distance, colour, alpha, additive,
    // hidden, order, name, save } -> id, or nil and why
    sky["add_object"] = [](const sol::table& t, sol::this_state ts) -> std::tuple<sol::object, sol::object> {
        prune();
        Obj o;
        const json j = fromLua(t);
        const bool save = j.contains("save") && j["save"].is_boolean() && j["save"].get<bool>();
        if (const std::string why = apply(j, o, luaDirs()); !why.empty()) {
            lua::log("sky.add_object: %s", why.c_str());
            return {sol::make_object(ts, sol::lua_nil), sol::make_object(ts, why)};
        }
        o.id = s_nextId++;
        o.owner = save ? kLevelOwner : lua::currentMod();
        o.generation = lua::generation();
        if (o.owner == -1) o.owner = kLevelOwner;  // (the console: kept like the level's)
        logf("sky", "sky object %d added (%s, %s): %s yaw %.1f pitch %.1f size %.1f parallax %.2f", o.id,
             o.owner == kLevelOwner ? "the level's" : lua::modName(o.owner), o.name.c_str(), o.image.c_str(), double(o.yaw), double(o.pitch),
             double(o.size), double(o.parallax));
        s_objs.push_back(std::move(o));
        return {sol::make_object(ts, s_objs.back().id), sol::make_object(ts, sol::lua_nil)};
    };
    // sky.set_object(id, { fields }) -> true, or false and why (fields left out stay)
    sky["set_object"] = [](int id, const sol::table& t, sol::this_state ts) -> std::tuple<bool, sol::object> {
        prune();
        Obj* o = find(id);
        if (!o) return {false, sol::make_object(ts, "no sky object " + std::to_string(id))};
        Obj copy = *o;
        const json j = fromLua(t);
        if (const std::string why = apply(j, copy, o->owner == kLevelOwner && !s_levelDirs.empty() ? s_levelDirs : luaDirs()); !why.empty())
            return {false, sol::make_object(ts, why)};
        if (j.contains("save") && j["save"].is_boolean()) copy.owner = j["save"].get<bool>() ? kLevelOwner : lua::currentMod();
        *o = std::move(copy);
        return {true, sol::make_object(ts, sol::lua_nil)};
    };
    sky["remove_object"] = [](int id) {
        prune();
        return std::erase_if(s_objs, [&](const Obj& o) { return o.id == id; }) > 0;
    };
    // sky.clear_objects() removes the calling mod's; sky.clear_objects(true) every one (the level's too)
    sky["clear_objects"] = [](sol::optional<bool> all) {
        prune();
        const int me = lua::currentMod();
        return int(std::erase_if(s_objs, [&](const Obj& o) { return all.value_or(false) || o.owner == me; }));
    };
    sky["get_objects"] = [](sol::this_state ts) {
        prune();
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const Obj& o : s_objs) out[i++] = luaTable(ts, toJson(o, false));
        return out;
    };
    // sky.get_pictures() -> { {name, file, source, pick, image}, ... }: every *_sky.png in the running custom level's
    // folder (source "level") and in every mod / built-in tool folder (source = its folder name). pick goes to
    // add_object / set_object as image; image goes to a ui.window item's image (its preview)
    sky["get_pictures"] = [](sol::this_state ts) {
        sol::state_view lua(ts);
        sol::table out = lua.create_table();
        int i = 1;
        for (const Listed& l : listPictures()) {
            const fs::path f = pathOf(l.file);
            std::string stem = utf8Of(f.stem());
            if (stem.size() > 4) stem.resize(stem.size() - 4);  // ("loronar_sky" -> "loronar")
            sol::table t = lua.create_table();
            t["name"] = stem;
            t["file"] = utf8Of(f.filename());
            t["source"] = l.source;
            t["pick"] = l.source + "|" + l.rel;
            t["image"] = "skypic:" + l.source + "|" + l.rel;
            out[i++] = t;
        }
        return out;
    };
    // sky.get_view() -> yaw, pitch (degrees) the camera looked at when the sky was last drawn: where add_object puts a
    // picture in the middle of the screen
    sky["get_view"] = []() -> std::tuple<double, double> {
        const float* d = s_viewFwd;
        return {std::atan2(double(d[0]), -double(d[2])) / kDeg, std::asin(std::clamp(double(d[1]), -1.0, 1.0)) / kDeg};
    };
}

}  // namespace rt::skyobj
