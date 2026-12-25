// Custom weapon models: see weapon_models.h (OBJECT-JSON.md section 16 "Models").
#include "weapon_models.h"
#include "game_addrs.h"
#include "game_constants.h"
#include "gfx_settings.h"
#include "lighting.h"
#include "lua_core.h"
#include "model_settings.h"
#include "object_track.h"
#include "play_mode.h"
#include "runtime.h"
#include "environment.h"
#include "world_spawn.h"
#include "placed_models.h"
#include "trees.h"
#include "turret.h"
#include "gfx/glow.h"
#include "gfx/gx_bridge.h"
#include "mod_config.h"  // (nlohmann/json)
#include "mods.h"

#include <png.h>
#include <xxhash.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <csetjmp>
#include <cstring>
#include <functional>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

namespace rt::wmodels {
namespace {
namespace fs = std::filesystem;
using json = nlohmann::json;

constexpr size_t kMaxAttached = 32;     // models drawn at once
// skins (custom entity models on game objects): one each, batched with the placed models, which have no cap. Only a
// bound against runaway scripts: the game's own object list runs out long before (was kMaxAttached, 32: the 33rd
// custom turret was left a bare host, BUGS 2.143)
constexpr size_t kMaxSkins = 4096;
constexpr size_t kMaxTriangles = 20000; // per model (more: the file is refused, logged)
constexpr u32 kMaxTexture = 512;        // textures are scaled to a power of two up to this

struct Part {
    std::vector<float> pos, nrm, uv;  // per vertex, model space (node transforms applied): 3, 3, 2 floats
    std::vector<float> col;           // COLOR_0 per vertex (r, g, b, a; turned from glTF's linear to display values), or none
    std::vector<u32> idx;             // triangles
    float colour[4] = {1, 1, 1, 1};   // baseColorFactor
    // the material's emissiveFactor (its largest part, 0..1): a lamp's lens, a lit window. Drawn that bright whatever
    // the light (1: full bright, the level's light not on it)
    float emissive = 0;
    // the material's emission as a glow (gfx/glow.h, the bloom): its emissiveTexture's PNG (written out to the user
    // folder's model_glow\; a plain white one when the material has only an emissiveFactor), "" none; its light: the
    // emissiveFactor x KHR_materials_emissive_strength x kEmissionGlow
    std::string glowPng;
    float glowRgb[3] = {0, 0, 0};
    int tex = -1;                     // into Model::textures (-1: plain white)
    // a glTF node named "foil+<deg>" / "foil-<deg>" (rs1_import.cpp: the RS1 X-wing's wing pairs): on the player skin,
    // turned round the model's Z axis through pivot (the node's origin) by deg x how open the S-foils are (+: the
    // +X side up). 0: a fixed part. Projectiles ignore it
    float foil = 0;
    float pivot[3] = {0, 0, 0};
    // under a glTF node named "collision..." or "..._col" / "..._collision" (model_collision.cpp): never drawn, the
    // model's collision mesh instead of its visible triangles
    bool collisionOnly = false;
    // under a glTF node named "..._light" / "..._glow" (model_settings.h): a light / glow marker, never drawn, no
    // collision; 0 none, else the index + 1 into Model::lights
    int marker = 0;
    std::string material;  // the glTF material's name ("" none)
    u8 alphaRef = 0;       // the material's alphaMode MASK cut-off (0-255; 0 none: blended / opaque as before)
    int joint = -1;        // the "_base" / "_head" / "_barrel" node it sits under (Model::joints; -1 none): a skin poses it
};
// a "_base" / "_head" / "_barrel" node (skins: a part that turns on its own, its children with it)
struct Joint {
    std::string name;
    int kind = 0;     // kPartBase, kPartHead, kPartBarrel
    int parent = -1;  // the joint it sits under (-1 none; always before it in the list)
    float pivot[3] = {0, 0, 0};  // its origin, model space (the turn goes round it)
    float ax[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};  // its axes, model space, unit: column c = axis c (x, y, z), row major
};
// a node that only marks a spot, its own mesh never drawn. "_muzzle": where a skinned object's shot leaves, its +Z (model
// forward when not turned) the shot's way; "_secondary" / "_contrail" / "_smoke" (Spot, ship_parts.h) the same way
struct Muzzle {
    std::string name;
    int joint = -1;
    float pos[3] = {0, 0, 0};
    float ax[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    const char* fix = "";  // (muzzleFromMesh: what it changed, for the log)
};
struct Texture {
    std::shared_ptr<std::vector<u8>> gc;  // GX RGBA8 tiles, every mip level after the one before
    u32 w = 0, h = 0, id = 0, levels = 1;
};
struct Model {
    std::vector<Part> parts;
    std::vector<Texture> textures;
    Texture white;
    size_t triangles = 0;
    float radius = 0, bottom = 0, top = 0;  // (Info: round the origin, lowest / highest Y)
    // model_collision.cpp: the collision triangles, model space, 9 floats each (the "collision" parts when it has
    // any, else every part)
    std::vector<float> collision;
    bool collisionNode = false;  // (true: from "collision" parts)
    // the visible parts' box (model space) and its 12 triangles (model_settings.h Collision "box" / "auto")
    float lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    std::vector<float> box;
    std::vector<Marker> lights;  // the "_light" / "_glow" markers (model_settings.h)
    std::vector<int> lightJoint;  // (each marker's joint, -1 none)
    std::vector<Joint> joints;    // the "_base" / "_head" / "_barrel" nodes, parents first
    std::vector<Muzzle> muzzles;  // the "_muzzle" nodes, in the file's order
    std::vector<Muzzle> spots[kSpots];  // the Spot nodes, by kind
    // each part's triangles for the GPU (residentPart: made on the first draw; [1] with normals, [0] without for the
    // effect models; null: a part not drawn, or drawn from the batch's own vertices)
    mutable std::vector<std::shared_ptr<const gfx::ResidentMesh>> resident[2];
    mutable bool residentMade[2] = {false, false};
};

std::map<std::string, fs::path> s_files;
std::map<std::string, fs::path> s_external;  // addExternal (rs1_import.cpp): setFiles keeps these; a model file of the same name wins
struct Cached {
    fs::path path;
    fs::file_time_type time{};
    std::chrono::steady_clock::time_point checked{};  // (the file's time looked at: once a second at most, modelOf)
    std::shared_ptr<Model> model;  // null: the file could not be read (logged once)
};
std::map<std::string, Cached> s_cache;

struct Attached {
    u32 obj = 0, handle = 0, vt = 0;
    std::shared_ptr<Model> model;
    std::string name;  // the model's (ModelRef.name)
    float m[9];  // ModelRotate x ModelScale (model space -> the projectile's own)
    float spin = 0;  // radians / s round its forward axis
    std::chrono::steady_clock::time_point born;
    float off[3] = {0, 0, 0};  // ModelRef.offset: m along the object's own (left, up, forward)
};
std::vector<Attached> s_attached;
// attachPlayer: the player craft's skin. Kept apart from the projectiles: never hidden / shown through setHidden (the
// craft's own draw is skipped in hle_game.cpp hle_CraftDraw while playerSkinned), not counted in kMaxAttached
std::optional<Attached> s_player;
std::vector<Fx> s_fx;  // setFx (sonic_mine.cpp): the effect models drawn each pass


std::string utf8Of(const fs::path& p) {
    const std::u8string s = p.u8string();
    return std::string(s.begin(), s.end());
}

// ---- textures ----

struct PngRead {
    const u8* data;
    size_t size, pos = 0;
};
void pngReadFn(png_structp png, png_bytep out, size_t n) {
    auto* r = static_cast<PngRead*>(png_get_io_ptr(png));
    if (n > r->size - r->pos) png_error(png, "unexpected end of data");
    std::memcpy(out, r->data + r->pos, n);
    r->pos += n;
}
// PNG bytes -> RGBA8 rows (libpng, as Aurora's png_io)
bool decodePng(const u8* data, size_t size, std::vector<u8>& rgba, u32& w, u32& h) {
    if (size < 8 || png_sig_cmp(data, 0, 8)) return false;
    png_structp png = png_create_read_struct(PNG_LIBPNG_VER_STRING, nullptr, nullptr, nullptr);
    if (!png) return false;
    png_infop info = png_create_info_struct(png);
    if (!info) {
        png_destroy_read_struct(&png, nullptr, nullptr);
        return false;
    }
    PngRead r{data, size};
    std::vector<png_bytep> rows;
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_read_struct(&png, &info, nullptr);
        return false;
    }
    png_set_read_fn(png, &r, pngReadFn);
    png_read_info(png, info);
    png_set_gray_to_rgb(png);
    png_set_filler(png, 0xFF, PNG_FILLER_AFTER);
    png_set_expand(png);
    png_set_strip_16(png);
    png_read_update_info(png, info);
    w = png_get_image_width(png, info), h = png_get_image_height(png, info);
    if (w == 0 || h == 0 || w > 8192 || h > 8192 || png_get_rowbytes(png, info) != size_t(w) * 4) {
        png_destroy_read_struct(&png, &info, nullptr);
        return false;
    }
    rgba.assign(size_t(w) * h * 4, 0);
    rows.resize(h);
    for (u32 y = 0; y < h; y++) rows[y] = rgba.data() + size_t(y) * w * 4;
    png_read_image(png, rows.data());
    png_read_end(png, nullptr);
    png_destroy_read_struct(&png, &info, nullptr);
    return true;
}

u32 potBelow(u32 v) {
    u32 p = 1;
    while (p * 2 <= v && p * 2 <= kMaxTexture) p *= 2;
    return std::max(p, 4u);
}

// RGBA8 rows (w x h) -> a power-of-two GX RGBA8 texture (bilinear scaled) with all its mip levels down to 1 x 1, each the
// 2 x 2 average of the one before (without them a model's texture sparkles from afar: 10-70 texels a pixel on a far Star
// Destroyer, BUGS-AND-FIXES 2.37): 4 x 4 texel blocks, each 32 bytes of AR pairs then 32 of GB; levels under 4 padded
Texture makeTexture(const std::vector<u8>& rgba, u32 w, u32 h) {
    Texture t;
    t.w = potBelow(w), t.h = potBelow(h);
    std::vector<u8> scaled(size_t(t.w) * t.h * 4);
    for (u32 y = 0; y < t.h; y++)
        for (u32 x = 0; x < t.w; x++) {
            const float fx = (float(x) + 0.5f) * float(w) / float(t.w) - 0.5f, fy = (float(y) + 0.5f) * float(h) / float(t.h) - 0.5f;
            const int x0 = std::clamp(int(std::floor(fx)), 0, int(w) - 1), y0 = std::clamp(int(std::floor(fy)), 0, int(h) - 1);
            const int x1 = std::min(x0 + 1, int(w) - 1), y1 = std::min(y0 + 1, int(h) - 1);
            const float ax = std::clamp(fx - float(x0), 0.f, 1.f), ay = std::clamp(fy - float(y0), 0.f, 1.f);
            for (int c = 0; c < 4; c++) {
                const auto at = [&](int xx, int yy) { return float(rgba[(size_t(yy) * w + size_t(xx)) * 4 + size_t(c)]); };
                const float v = (at(x0, y0) * (1 - ax) + at(x1, y0) * ax) * (1 - ay) + (at(x0, y1) * (1 - ax) + at(x1, y1) * ax) * ay;
                scaled[(size_t(y) * t.w + x) * 4 + size_t(c)] = u8(std::clamp(v + 0.5f, 0.f, 255.f));
            }
        }
    t.gc = std::make_shared<std::vector<u8>>();
    t.levels = 0;
    for (u32 lw = t.w, lh = t.h;; t.levels++) {
        for (u32 by = 0; by < lh; by += 4)
            for (u32 bx = 0; bx < lw; bx += 4) {
                u8 out[64];
                for (u32 k = 0; k < 16; k++) {
                    const u32 x = std::min(bx + (k & 3), lw - 1), y = std::min(by + (k >> 2), lh - 1);
                    const u8* p = scaled.data() + (size_t(y) * lw + x) * 4;
                    out[2 * k] = p[3], out[2 * k + 1] = p[0];
                    out[32 + 2 * k] = p[1], out[33 + 2 * k] = p[2];
                }
                t.gc->insert(t.gc->end(), out, out + 64);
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
    t.levels++;
    t.id = gfx::newTextureId();
    return t;
}

// ---- glTF ----

struct Glb {
    json j;
    std::vector<u8> bin;
    fs::path dir;
};

// an accessor as floats (n components each; normalized integers to 0..1), or indices as u32
bool readAccessor(const Glb& g, int index, int comps, std::vector<float>& out, std::string& why) {
    const json& accs = g.j["accessors"];
    if (index < 0 || !accs.is_array() || size_t(index) >= accs.size()) return why = "accessor missing", false;
    const json& a = accs[size_t(index)];
    if (a.contains("sparse")) return why = "sparse accessors are not read", false;
    const int ct = a.value("componentType", 0);
    const size_t count = a.value("count", size_t(0));
    const std::string type = a.value("type", std::string());
    const int want = type == "SCALAR" ? 1 : type == "VEC2" ? 2 : type == "VEC3" ? 3 : type == "VEC4" ? 4 : 0;
    if (want != comps) return why = "accessor type " + type, false;
    const size_t csize = ct == 5126 || ct == 5125 ? 4 : ct == 5123 || ct == 5122 ? 2 : ct == 5121 || ct == 5120 ? 1 : 0;
    if (!csize) return why = "component type " + std::to_string(ct), false;
    out.assign(count * size_t(comps), 0.f);
    if (!a.contains("bufferView")) return true;  // (all zeros)
    const json& bvs = g.j["bufferViews"];
    const size_t bvi = a["bufferView"].get<size_t>();
    if (!bvs.is_array() || bvi >= bvs.size()) return why = "bufferView missing", false;
    const json& bv = bvs[bvi];
    if (bv.value("buffer", 0) != 0) return why = "only the .glb's own buffer is read", false;
    const size_t off = bv.value("byteOffset", size_t(0)) + a.value("byteOffset", size_t(0));
    const size_t stride = bv.value("byteStride", csize * size_t(comps));
    const bool norm = a.value("normalized", false);
    if (count && off + (count - 1) * stride + csize * size_t(comps) > g.bin.size()) return why = "accessor past the buffer", false;
    for (size_t i = 0; i < count; i++)
        for (int c = 0; c < comps; c++) {
            const u8* p = g.bin.data() + off + i * stride + size_t(c) * csize;
            float v = 0;
            switch (ct) {
            case 5126: std::memcpy(&v, p, 4); break;
            case 5125: { u32 x; std::memcpy(&x, p, 4); v = float(x); break; }
            case 5123: { u16 x; std::memcpy(&x, p, 2); v = norm ? float(x) / 65535.f : float(x); break; }
            case 5122: { s16 x; std::memcpy(&x, p, 2); v = norm ? std::max(float(x) / 32767.f, -1.f) : float(x); break; }
            case 5121: v = norm ? float(p[0]) / 255.f : float(p[0]); break;
            case 5120: v = norm ? std::max(float(s8(p[0])) / 127.f, -1.f) : float(s8(p[0])); break;
            }
            out[i * size_t(comps) + size_t(c)] = v;
        }
    return true;
}

using Mat4 = std::array<float, 16>;  // column major (glTF's)
Mat4 identity() { return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1}; }
Mat4 mul(const Mat4& a, const Mat4& b) {
    Mat4 r{};
    for (int c = 0; c < 4; c++)
        for (int rr = 0; rr < 4; rr++) {
            float s = 0;
            for (int k = 0; k < 4; k++) s += a[size_t(k * 4 + rr)] * b[size_t(c * 4 + k)];
            r[size_t(c * 4 + rr)] = s;
        }
    return r;
}
Mat4 nodeMatrix(const json& n) {
    if (n.contains("matrix") && n["matrix"].is_array() && n["matrix"].size() == 16) {
        Mat4 m;
        for (size_t i = 0; i < 16; i++) m[i] = n["matrix"][i].get<float>();
        return m;
    }
    float t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
    if (n.contains("translation")) for (size_t i = 0; i < 3; i++) t[i] = n["translation"][i].get<float>();
    if (n.contains("rotation")) for (size_t i = 0; i < 4; i++) q[i] = n["rotation"][i].get<float>();
    if (n.contains("scale")) for (size_t i = 0; i < 3; i++) s[i] = n["scale"][i].get<float>();
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float r[9] = {1 - 2 * (y * y + z * z), 2 * (x * y + z * w), 2 * (x * z - y * w),   // column 0
                        2 * (x * y - z * w), 1 - 2 * (x * x + z * z), 2 * (y * z + x * w),   // column 1
                        2 * (x * z + y * w), 2 * (y * z - x * w), 1 - 2 * (x * x + y * y)};  // column 2
    Mat4 m = identity();
    for (int c = 0; c < 3; c++)
        for (int rr = 0; rr < 3; rr++) m[size_t(c * 4 + rr)] = r[c * 3 + rr] * s[c];
    for (int k = 0; k < 3; k++) m[size_t(12 + k)] = t[k];
    return m;
}

// a texture's image file bytes: PNG in a bufferView, or a file named by uri beside the .glb (empty: none)
std::vector<u8> imageBytes(const Glb& g, int texIndex, std::set<std::string>& notes) {
    std::vector<u8> bytes;
    const json& texs = g.j["textures"];
    if (!texs.is_array() || texIndex < 0 || size_t(texIndex) >= texs.size() || !texs[size_t(texIndex)].contains("source"))
        return bytes;
    const size_t src = texs[size_t(texIndex)]["source"].get<size_t>();
    const json& imgs = g.j["images"];
    if (!imgs.is_array() || src >= imgs.size()) return bytes;
    const json& im = imgs[src];
    if (im.contains("bufferView")) {
        const json& bv = g.j["bufferViews"][im["bufferView"].get<size_t>()];
        const size_t off = bv.value("byteOffset", size_t(0)), len = bv.value("byteLength", size_t(0));
        if (off + len <= g.bin.size()) bytes.assign(g.bin.begin() + long(off), g.bin.begin() + long(off + len));
    } else if (im.contains("uri") && im["uri"].is_string()) {
        const std::string uri = im["uri"].get<std::string>();
        if (uri.rfind("data:", 0) == 0) notes.insert("data: URI images are not read (export as .glb)");
        else {
            std::ifstream f(g.dir / fs::path(std::u8string(uri.begin(), uri.end())), std::ios::binary);
            bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
        }
    }
    return bytes;
}

// a material's texture: PNG in a bufferView, or a .png file named by uri beside the .glb
int textureOf(const Glb& g, Model& model, std::map<int, int>& done, int texIndex, std::set<std::string>& notes) {
    if (const auto it = done.find(texIndex); it != done.end()) return it->second;
    int result = -1;
    const std::vector<u8> bytes = imageBytes(g, texIndex, notes);
    std::vector<u8> rgba;
    u32 w = 0, h = 0;
    if (!bytes.empty() && decodePng(bytes.data(), bytes.size(), rgba, w, h)) {
        model.textures.push_back(makeTexture(rgba, w, h));
        result = int(model.textures.size()) - 1;
    } else if (texIndex >= 0) {
        notes.insert("a texture that is not a PNG (or unreadable) is drawn white");
    }
    done[texIndex] = result;
    return result;
}

// Emission as a glow: the glow of a glTF emission of 1 (Blender: Emission Strength 1). A quarter: Blender scenes use strengths
// of 4 - 5 for lit windows, which at 1 each blew them out to a solid band (the glow masks' default gain is 1.5)
constexpr float kEmissionGlow = 0.25f;
// a PNG for the glow masks (Aurora reads them from files): the user folder's model_glow\<hash>.png, written once;
// "" when it can't be
std::string glowFile(const std::vector<u8>& png) {
    static const std::string dir = mods::userDir() + "model_glow";
    char name[32];
    std::snprintf(name, sizeof name, "/%016llx.png", static_cast<unsigned long long>(XXH3_64bits(png.data(), png.size())));
    const std::string path = dir + name;
    const fs::path fp(std::u8string(path.begin(), path.end()));
    std::error_code ec;
    if (fs::exists(fp, ec)) return path;
    fs::create_directories(fp.parent_path(), ec);
    std::ofstream f(fp, std::ios::binary);
    f.write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
    return f ? path : std::string();
}
// a 1 x 1 white PNG as a glow mask file (a part glowing all over)
const std::string& whiteGlowFile() {
    static constexpr u8 kWhite[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01,
        0x00, 0x00, 0x00, 0x01, 0x08, 0x02, 0x00, 0x00, 0x00, 0x90, 0x77, 0x53, 0xDE, 0x00, 0x00, 0x00, 0x0C, 0x49, 0x44, 0x41,
        0x54, 0x78, 0x9C, 0x63, 0xF8, 0xFF, 0xFF, 0x3F, 0x00, 0x05, 0xFE, 0x02, 0xFE, 0x0D, 0xEF, 0x46, 0xB8, 0x00, 0x00, 0x00,
        0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};
    static const std::string path = glowFile(std::vector<u8>(std::begin(kWhite), std::end(kWhite)));
    return path;
}
// a material's emission (emissiveFactor x KHR_materials_emissive_strength, its emissiveTexture) into the part's glow
void emissionGlow(const Glb& g, const json& mat, Part& p, std::set<std::string>& notes) {
    float rgb[3] = {0, 0, 0};
    if (const json ef = mat.value("emissiveFactor", json::array()); ef.is_array() && ef.size() >= 3)
        for (size_t k = 0; k < 3; k++) rgb[k] = ef[k].is_number() ? std::max(ef[k].get<float>(), 0.f) : 0.f;
    if (rgb[0] + rgb[1] + rgb[2] <= 0.f) return;
    float strength = 1.f;
    if (const json ext = mat.value("extensions", json::object()); ext.contains("KHR_materials_emissive_strength"))
        strength = ext["KHR_materials_emissive_strength"].value("emissiveStrength", 1.f);
    std::vector<u8> png;
    if (mat.contains("emissiveTexture")) {
        if (mat["emissiveTexture"].value("texCoord", 0) != 0) notes.insert("only TEXCOORD_0 is read");
        png = imageBytes(g, mat["emissiveTexture"].value("index", -1), notes);
        if (png.size() < 8 || std::memcmp(png.data(), "\x89PNG", 4) != 0) {
            if (!png.empty()) notes.insert("an emission texture that is not a PNG gives no glow");
            return;
        }
    }
    p.glowPng = png.empty() ? whiteGlowFile() : glowFile(png);  // (no emissiveTexture: the whole part glows)
    for (int k = 0; k < 3; k++) p.glowRgb[k] = std::clamp(rgb[k] * std::max(strength, 0.f) * kEmissionGlow, 0.f, 8.f);
}

// a word (lower case) in a node name, any case, not run on into more letters. plural: an "s" may follow it. start: at the
// name's start or after a "_" (else anywhere: a word that brings its own "_")
bool nameHas(std::string nm, const std::string& w, bool plural, bool start) {
    for (char& ch : nm) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    for (size_t at = nm.find(w); at != std::string::npos; at = nm.find(w, at + 1)) {
        size_t end = at + w.size();
        if (plural && end < nm.size() && nm[end] == 's') end++;
        if ((!start || at == 0 || nm[at - 1] == '_') && (end == nm.size() || !std::isalpha(static_cast<unsigned char>(nm[end])))) return true;
    }
    return false;
}

// a marker's node name: the word "_light" (1) or "_glow" (2) anywhere in it: "lamp_light", "wing_lights",
// "_light_lampPost", "roof_red_beacon_glow", "lamp_light.001", "_glow2"; "lamp_lightpole" is not one
int markerKind(const std::string& nm) { return nameHas(nm, "_light", true, false) ? 1 : nameHas(nm, "_glow", true, false) ? 2 : 0; }

// a Spot's node name, -1 none: "wingtip_contrails", "barrel_smoke.001", "secondary_1" (it wins over a part word in the
// same name: "barrel_smoke" is no barrel; a marker word wins over it: "secondary_light" is a light)
int spotKind(const std::string& nm) {
    if (markerKind(nm)) return -1;
    for (int k = 0; k < kSpots; k++)
        if (nameHas(nm, kSpotWords[k], true, true)) return k;
    return -1;
}

// a part word in a node name (any case): after a "_" or at the name's start, not run on into more letters (partKind:
// "base" 1, "head" 2, "barrel" 3, "muzzle" 4; "turret_head", "_barrel_left", "gun_muzzle.001", "muzzle_1"; "_header"
// and "flathead" are not one)
constexpr int kPartBase = 1, kPartHead = 2, kPartBarrel = 3, kPartMuzzle = 4;
int partKind(const std::string& nm) {
    const auto word = [&](const char* w) { return nameHas(nm, w, false, true); };
    return word("muzzle") ? kPartMuzzle : word("barrel") ? kPartBarrel : word("head") ? kPartHead : word("base") ? kPartBase : 0;
}
const char* partWord(int kind) {
    return kind == kPartBase ? "base" : kind == kPartHead ? "head" : kind == kPartBarrel ? "barrel" : kind == kPartMuzzle ? "muzzle" : "";
}
// a node matrix's 3 x 3 axes, unit length (row major: column c = axis c), and its origin
void axesOf(const std::array<float, 16>& m, float ax[9], float pos[3]) {
    for (int c = 0; c < 3; c++) {
        float l = 0;
        for (int r = 0; r < 3; r++) l += m[size_t(c * 4 + r)] * m[size_t(c * 4 + r)];
        l = std::sqrt(l);
        for (int r = 0; r < 3; r++) ax[r * 3 + c] = l > 1e-8f ? m[size_t(c * 4 + r)] / l : (r == c ? 1.f : 0.f);
        pos[c] = m[size_t(12 + c)];
    }
}
// a "_muzzle" node whose origin lies away from its own mesh (an origin left on the model's centre in Blender): the spot is
// its mesh's box centre. A mirrored one (negative scale) whose +Z then points behind the model is turned round its Y:
// a mirror copy of a forward muzzle fires forward too (BUGS-AND-FIXES 2.153)
void muzzleFromMesh(const json& j, const json& n, const std::array<float, 16>& m, Muzzle& mz) {
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    const json& meshes = j["meshes"];
    const json& acc = j["accessors"];
    if (n.contains("mesh") && meshes.is_array() && acc.is_array() && n["mesh"].get<size_t>() < meshes.size())
        for (const json& prim : meshes[n["mesh"].get<size_t>()].value("primitives", json::array())) {
            const json& at = prim.value("attributes", json::object());
            if (!at.contains("POSITION") || at["POSITION"].get<size_t>() >= acc.size()) continue;
            const json& a = acc[at["POSITION"].get<size_t>()];
            const json mn = a.value("min", json::array()), mx = a.value("max", json::array());
            if (mn.size() < 3 || mx.size() < 3) continue;
            for (size_t c = 0; c < 3; c++) lo[c] = std::min(lo[c], mn[c].get<float>()), hi[c] = std::max(hi[c], mx[c].get<float>());
        }
    if (lo[0] <= hi[0]) {
        const float grow = 0.25f * std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]}) + 1e-3f;
        bool inside = true;
        for (int c = 0; c < 3; c++) inside = inside && lo[c] - grow <= 0.f && 0.f <= hi[c] + grow;
        if (!inside) {
            const float l[3] = {(lo[0] + hi[0]) / 2, (lo[1] + hi[1]) / 2, (lo[2] + hi[2]) / 2};
            for (int r = 0; r < 3; r++) mz.pos[r] = m[size_t(12 + r)] + m[size_t(r)] * l[0] + m[size_t(4 + r)] * l[1] + m[size_t(8 + r)] * l[2];
            mz.fix = "spot from its mesh";
        }
    }
    const float det = m[0] * (m[5] * m[10] - m[9] * m[6]) - m[4] * (m[1] * m[10] - m[9] * m[2]) + m[8] * (m[1] * m[6] - m[5] * m[2]);
    if (det < 0 && mz.ax[8] < 0) {
        for (int r = 0; r < 3; r++) mz.ax[r * 3] = -mz.ax[r * 3], mz.ax[r * 3 + 2] = -mz.ax[r * 3 + 2];
        mz.fix = *mz.fix ? "spot from its mesh, mirrored: turned forward" : "mirrored: turned forward";
    }
}

std::shared_ptr<Model> loadGlb(const fs::path& path, std::string& why) {
    std::ifstream f(path, std::ios::binary);
    std::vector<u8> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const auto u32At = [&](size_t o) { u32 v; std::memcpy(&v, d.data() + o, 4); return v; };
    if (d.size() < 20 || u32At(0) != 0x46546C67u) return why = "not a .glb (glTF binary) file", nullptr;
    if (u32At(4) != 2) return why = "glTF version " + std::to_string(u32At(4)) + ", not 2", nullptr;
    Glb g;
    g.dir = path.parent_path();
    for (size_t o = 12; o + 8 <= d.size();) {
        const u32 len = u32At(o), type = u32At(o + 4);
        if (o + 8 + len > d.size()) return why = "a chunk runs past the end of the file", nullptr;
        if (type == 0x4E4F534Au) g.j = json::parse(d.begin() + long(o + 8), d.begin() + long(o + 8 + len), nullptr, false);
        else if (type == 0x004E4942u) g.bin.assign(d.begin() + long(o + 8), d.begin() + long(o + 8 + len));
        o += 8 + ((len + 3) & ~3u);
    }
    if (g.j.is_discarded() || !g.j.is_object()) return why = "its JSON chunk is not valid", nullptr;
    std::set<std::string> notes;
    if (g.j.contains("animations")) notes.insert("animations are not played");
    if (g.j.contains("skins")) notes.insert("skins are not read (the mesh is drawn in its rest pose)");
    auto model = std::make_shared<Model>();
    {  // (a 4 x 4 white texture for parts with none)
        std::vector<u8> white(4 * 4 * 4, 255);
        model->white = makeTexture(white, 4, 4);
    }
    std::map<int, int> texDone;
    size_t tris = 0;
    const json& nodes = g.j["nodes"];
    const json& meshes = g.j["meshes"];
    std::function<void(size_t, const Mat4&, int, bool, int)> walk = [&](size_t ni, const Mat4& parent, int depth, bool colNode, int joint) {
        if (!nodes.is_array() || ni >= nodes.size() || depth > 32) return;
        const json& n = nodes[ni];
        const Mat4 m = mul(parent, nodeMatrix(n));
        // a part word (skins): "_base" / "_head" / "_barrel" start a joint for it and its children; a "_muzzle" and the
        // Spot words only mark a spot (its own mesh is not drawn, no collision)
        const int spot = colNode ? -1 : spotKind(n.value("name", std::string()));
        const int pk = colNode ? 0 : spot >= 0 ? kPartMuzzle : partKind(n.value("name", std::string()));
        if (pk == kPartMuzzle) {
            Muzzle mz;
            mz.name = n.value("name", std::string()), mz.joint = joint;
            axesOf(m, mz.ax, mz.pos);
            muzzleFromMesh(g.j, n, m, mz);
            (spot >= 0 ? model->spots[spot] : model->muzzles).push_back(std::move(mz));
        } else if (pk) {
            Joint jt;
            jt.name = n.value("name", std::string()), jt.kind = pk, jt.parent = joint;
            axesOf(m, jt.ax, jt.pivot);
            model->joints.push_back(std::move(jt));
            joint = int(model->joints.size()) - 1;
        }
        // a light / glow marker node: its own mesh only (its children are ordinary parts)
        int marker = 0;
        if (const int kind = markerKind(n.value("name", std::string())); kind && n.contains("mesh")) {
            Marker mk;
            mk.kind = kind;
            mk.name = n.value("name", std::string());
            model->lights.push_back(std::move(mk));
            model->lightJoint.push_back(joint);
            marker = int(model->lights.size());
        }
        float foil = 0;
        if (const std::string nm = n.value("name", std::string()); nm.rfind("foil", 0) == 0 && nm.size() > 4) {
            const float deg = std::strtof(nm.c_str() + 4, nullptr);
            if (std::isfinite(deg) && std::fabs(deg) <= 90.f) foil = deg;
        }
        if (std::string nm = n.value("name", std::string()); !nm.empty()) {  // (a collision node: it and its children)
            for (char& ch : nm) ch = char(std::tolower(static_cast<unsigned char>(ch)));
            const auto ends = [&](const char* e) { const size_t l = std::strlen(e); return nm.size() >= l && nm.compare(nm.size() - l, l, e) == 0; };
            if (nm.rfind("collision", 0) == 0 || ends("_col") || ends("_collision")) colNode = true;
        }
        if (pk != kPartMuzzle && n.contains("mesh") && meshes.is_array() && n["mesh"].get<size_t>() < meshes.size()) {
            for (const json& prim : meshes[n["mesh"].get<size_t>()].value("primitives", json::array())) {
                if (prim.value("mode", 4) != 4) {
                    notes.insert("primitives that are not triangle lists are skipped");
                    continue;
                }
                const json& at = prim["attributes"];
                if (!at.contains("POSITION")) continue;
                if (prim.contains("targets")) notes.insert("morph targets are not read");
                Part p;
                std::vector<float> pos, nrm, uv, idx;
                std::string w;
                if (!readAccessor(g, at["POSITION"].get<int>(), 3, pos, w)) {
                    notes.insert("POSITION: " + w);
                    continue;
                }
                const size_t nv = pos.size() / 3;
                if (at.contains("NORMAL") && !readAccessor(g, at["NORMAL"].get<int>(), 3, nrm, w)) nrm.clear();
                if (at.contains("TEXCOORD_0") && !readAccessor(g, at["TEXCOORD_0"].get<int>(), 2, uv, w)) uv.clear();
                std::vector<float> col;  // (COLOR_0: VEC4 or VEC3; linear in glTF, our vertex colours are display values)
                if (at.contains("COLOR_0")) {
                    std::string cw;
                    if (readAccessor(g, at["COLOR_0"].get<int>(), 4, col, cw)) {
                    } else if (std::vector<float> c3; readAccessor(g, at["COLOR_0"].get<int>(), 3, c3, cw)) {
                        col.clear();
                        for (size_t i = 0; i + 2 < c3.size(); i += 3) col.insert(col.end(), {c3[i], c3[i + 1], c3[i + 2], 1.f});
                    } else {
                        col.clear();
                        notes.insert("COLOR_0: " + cw);
                    }
                    if (col.size() != nv * 4) col.clear();
                    for (size_t i = 0; i < col.size(); i++) {
                        const float c = std::clamp(col[i], 0.f, 1.f);
                        col[i] = (i & 3) == 3 ? c : (c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.f / 2.4f) - 0.055f);
                    }
                }
                p.col = std::move(col);
                if (prim.contains("indices")) {
                    if (!readAccessor(g, prim["indices"].get<int>(), 1, idx, w)) {
                        notes.insert("indices: " + w);
                        continue;
                    }
                } else {
                    for (size_t i = 0; i < nv; i++) idx.push_back(float(i));
                }
                const size_t nt = idx.size() / 3;
                if (tris + nt > kMaxTriangles) {
                    notes.insert("more than " + std::to_string(kMaxTriangles) + " triangles: the rest left out");
                    continue;
                }
                tris += nt;
                // node transform: positions with m, normals with m's 3 x 3 inverse transpose (non-uniform scale):
                // the cofactors = det x the inverse transpose, so x det's sign, or a mirrored node (a negative scale)
                // would turn its normals inside out
                const float a = m[0], b = m[4], c = m[8], dd = m[1], e = m[5], ff = m[9], gg = m[2], h = m[6], k = m[10];
                const float det = a * (e * k - ff * h) - b * (dd * k - ff * gg) + c * (dd * h - e * gg);
                const float sg = det < 0 ? -1.f : 1.f;
                const float cof[9] = {sg * (e * k - ff * h), -sg * (dd * k - ff * gg), sg * (dd * h - e * gg),  // rows
                                      -sg * (b * k - c * h), sg * (a * k - c * gg), -sg * (a * h - b * gg),
                                      sg * (b * ff - c * e), -sg * (a * ff - c * dd), sg * (a * e - b * dd)};
                p.pos.resize(nv * 3), p.nrm.assign(nv * 3, 0.f), p.uv.assign(nv * 2, 0.f);
                for (size_t i = 0; i < nv; i++) {
                    const float* v = &pos[i * 3];
                    for (int r = 0; r < 3; r++) p.pos[i * 3 + size_t(r)] = m[size_t(r)] * v[0] + m[size_t(4 + r)] * v[1] + m[size_t(8 + r)] * v[2] + m[size_t(12 + r)];
                    if (nrm.size() == nv * 3) {
                        const float* q = &nrm[i * 3];
                        float o[3];
                        for (int r = 0; r < 3; r++) o[r] = cof[r * 3] * q[0] + cof[r * 3 + 1] * q[1] + cof[r * 3 + 2] * q[2];
                        const float l = std::sqrt(o[0] * o[0] + o[1] * o[1] + o[2] * o[2]);
                        for (int r = 0; r < 3; r++) p.nrm[i * 3 + size_t(r)] = l > 1e-8f ? o[r] / l : 0.f;
                    }
                    if (uv.size() == nv * 2) p.uv[i * 2] = uv[i * 2], p.uv[i * 2 + 1] = uv[i * 2 + 1];
                }
                for (float x : idx) {
                    const u32 i = u32(x);
                    if (i >= nv) {
                        notes.insert("an index past the vertices");
                        p.idx.clear();
                        break;
                    }
                    p.idx.push_back(i);
                }
                p.idx.resize(p.idx.size() / 3 * 3);
                if (nrm.size() != nv * 3) {  // no NORMAL: flat ones (as glTF asks), each triangle its own 3 vertices
                    Part f;
                    const size_t nc = p.idx.size();
                    f.pos.resize(nc * 3), f.nrm.resize(nc * 3), f.uv.resize(nc * 2), f.idx.resize(nc);
                    if (!p.col.empty()) f.col.resize(nc * 4);
                    for (size_t t = 0; t + 2 < nc; t += 3) {
                        const float* v0 = &p.pos[p.idx[t] * 3];
                        const float* v1 = &p.pos[p.idx[t + 1] * 3];
                        const float* v2 = &p.pos[p.idx[t + 2] * 3];
                        const float u1[3] = {v1[0] - v0[0], v1[1] - v0[1], v1[2] - v0[2]}, u2[3] = {v2[0] - v0[0], v2[1] - v0[1], v2[2] - v0[2]};
                        float cr[3] = {u1[1] * u2[2] - u1[2] * u2[1], u1[2] * u2[0] - u1[0] * u2[2], u1[0] * u2[1] - u1[1] * u2[0]};
                        // (a mirrored node turns the winding round, and glTF's front face with it: the face still points out)
                        const float l = std::sqrt(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
                        for (float& x : cr) x = l > 1e-12f ? sg * x / l : 0.f;
                        for (size_t q = 0; q < 3; q++) {
                            const size_t s = p.idx[t + q], o = t + q;
                            f.idx[o] = u32(o);
                            for (size_t r = 0; r < 3; r++) f.pos[o * 3 + r] = p.pos[s * 3 + r], f.nrm[o * 3 + r] = cr[r];
                            f.uv[o * 2] = p.uv[s * 2], f.uv[o * 2 + 1] = p.uv[s * 2 + 1];
                            if (!p.col.empty())
                                for (size_t r = 0; r < 4; r++) f.col[o * 4 + r] = p.col[s * 4 + r];
                        }
                    }
                    p.pos = std::move(f.pos), p.nrm = std::move(f.nrm), p.uv = std::move(f.uv), p.idx = std::move(f.idx);
                    if (!p.col.empty()) p.col = std::move(f.col);
                }
                if (prim.contains("material")) {
                    const json& mats = g.j["materials"];
                    const size_t mi = prim["material"].get<size_t>();
                    if (mats.is_array() && mi < mats.size()) {
                        p.material = mats[mi].value("name", std::string());
                        if (mats[mi].value("alphaMode", std::string()) == "MASK")
                            p.alphaRef = u8(std::clamp(int(std::lround(mats[mi].value("alphaCutoff", 0.5) * 255.0)), 1, 254));
                        if (const json ef = mats[mi].value("emissiveFactor", json::array()); ef.is_array())
                            for (const json& e : ef)
                                if (e.is_number()) p.emissive = std::max(p.emissive, std::clamp(e.get<float>(), 0.f, 1.f));
                        emissionGlow(g, mats[mi], p, notes);
                        const json pbr = mats[mi].value("pbrMetallicRoughness", json::object());
                        if (pbr.contains("baseColorFactor"))
                            for (size_t i = 0; i < 4; i++) p.colour[i] = std::clamp(pbr["baseColorFactor"][i].get<float>(), 0.f, 1.f);
                        if (pbr.contains("baseColorTexture")) {
                            if (pbr["baseColorTexture"].value("texCoord", 0) != 0) notes.insert("only TEXCOORD_0 is read");
                            p.tex = textureOf(g, *model, texDone, pbr["baseColorTexture"].value("index", -1), notes);
                        }
                    }
                }
                p.foil = foil;
                p.collisionOnly = colNode;
                p.marker = marker;
                p.joint = joint;
                for (int r = 0; r < 3; r++) p.pivot[r] = m[size_t(12 + r)];
                if (!p.idx.empty()) model->parts.push_back(std::move(p));
            }
        }
        if (n.contains("children"))
            for (const json& c : n["children"]) walk(c.get<size_t>(), m, depth + 1, colNode, joint);
    };
    const json& scenes = g.j["scenes"];
    const size_t si = g.j.value("scene", size_t(0));
    if (scenes.is_array() && si < scenes.size() && scenes[si].contains("nodes")) {
        for (const json& n : scenes[si]["nodes"]) walk(n.get<size_t>(), identity(), 0, false, -1);
    } else if (nodes.is_array()) {  // (no scene: every node that is nobody's child)
        std::set<size_t> children;
        for (const json& n : nodes)
            if (n.contains("children"))
                for (const json& c : n["children"]) children.insert(c.get<size_t>());
        for (size_t i = 0; i < nodes.size(); i++)
            if (!children.count(i)) walk(i, identity(), 0, false, -1);
    }
    for (const std::string& n : notes) logf("models", "%s: %s", utf8Of(path).c_str(), n.c_str());
    if (model->parts.empty()) return why = "no triangle meshes found", nullptr;
    model->triangles = tris;
    for (const Part& p : model->parts) model->collisionNode = model->collisionNode || p.collisionOnly;
    for (const Part& p : model->parts) {
        if (p.collisionOnly != model->collisionNode || p.marker) continue;
        for (const u32 i : p.idx)
            for (int r = 0; r < 3; r++) model->collision.push_back(p.pos[size_t(i) * 3 + size_t(r)]);
    }
    bool first = true;
    for (const Part& p : model->parts)
        for (size_t i = 0; i + 2 < p.pos.size(); i += 3) {
            const float x = p.pos[i], y = p.pos[i + 1], z = p.pos[i + 2];
            model->radius = std::max(model->radius, std::sqrt(x * x + y * y + z * z));
            if (first) model->bottom = model->top = y, first = false;
            model->bottom = std::min(model->bottom, y), model->top = std::max(model->top, y);
        }
    // the visible parts' box and its 12 triangles (Collision "box"; "auto" with no collision parts)
    first = true;
    for (const Part& p : model->parts) {
        if (p.collisionOnly || p.marker) continue;
        for (size_t i = 0; i + 2 < p.pos.size(); i += 3) {
            if (first)
                for (int k = 0; k < 3; k++) model->lo[k] = model->hi[k] = p.pos[i + size_t(k)];
            first = false;
            for (int k = 0; k < 3; k++)
                model->lo[k] = std::min(model->lo[k], p.pos[i + size_t(k)]), model->hi[k] = std::max(model->hi[k], p.pos[i + size_t(k)]);
        }
    }
    {
        const float* lo = model->lo;
        const float* hi = model->hi;
        const auto corner = [&](int c) { return std::array<float, 3>{c & 1 ? hi[0] : lo[0], c & 2 ? hi[1] : lo[1], c & 4 ? hi[2] : lo[2]}; };
        // two triangles a face, facing out: -x, +x, -y, +y, -z, +z (corner bits: 1 x, 2 y, 4 z)
        static constexpr int kFaces[6][4] = {{0, 4, 6, 2}, {1, 3, 7, 5}, {0, 1, 5, 4}, {2, 6, 7, 3}, {0, 2, 3, 1}, {4, 5, 7, 6}};
        for (const auto& f : kFaces)
            for (const int t : {0, 1}) {
                const int q[3] = {f[0], f[1 + t], f[2 + t]};
                for (const int c : q)
                    for (const float v : corner(c)) model->box.push_back(v);
            }
    }
    // the markers: the middle of each one's triangles; a flat one (its faces all one way: a triangle, a plane) also
    // points the way its face does (the winding's normal, area weighted), else it shines all round
    for (size_t mi = 0; mi < model->lights.size(); mi++) {
        Marker& mk = model->lights[mi];
        float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f}, nsum[3] = {0, 0, 0};
        double area = 0;
        for (const Part& p : model->parts) {
            if (p.marker != int(mi + 1)) continue;
            for (size_t i = 0; i + 2 < p.pos.size(); i += 3)
                for (int k = 0; k < 3; k++) lo[k] = std::min(lo[k], p.pos[i + size_t(k)]), hi[k] = std::max(hi[k], p.pos[i + size_t(k)]);
            for (size_t t = 0; t + 2 < p.idx.size(); t += 3) {
                const float* a = &p.pos[size_t(p.idx[t]) * 3];
                const float* b = &p.pos[size_t(p.idx[t + 1]) * 3];
                const float* c = &p.pos[size_t(p.idx[t + 2]) * 3];
                const float u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]}, v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                const float cr[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]};
                for (int k = 0; k < 3; k++) nsum[k] += cr[k];
                area += std::sqrt(double(cr[0]) * cr[0] + double(cr[1]) * cr[1] + double(cr[2]) * cr[2]);
            }
        }
        if (lo[0] > hi[0]) continue;  // (no triangles: stays at the origin, shining all round)
        for (int k = 0; k < 3; k++) mk.pos[k] = (lo[k] + hi[k]) * 0.5f, mk.radius = std::max(mk.radius, (hi[k] - lo[k]) * 0.5f);
        const double nl = std::sqrt(double(nsum[0]) * nsum[0] + double(nsum[1]) * nsum[1] + double(nsum[2]) * nsum[2]);
        if (area > 1e-12 && nl / area > 0.9)
            for (int k = 0; k < 3; k++) mk.dir[k] = float(nsum[k] / nl);
    }
    rt::lua::log("models: %s: %zu triangles, %zu part(s), %zu texture(s)", utf8Of(path).c_str(), tris, model->parts.size(),
                 model->textures.size());
    if (!model->joints.empty() || !model->muzzles.empty()) {
        std::string list;
        for (const Joint& j : model->joints) list += std::string(list.empty() ? "" : ", ") + j.name + " (" + partWord(j.kind) + ")";
        for (const Muzzle& mz : model->muzzles) list += std::string(list.empty() ? "" : ", ") + mz.name + " (muzzle" + (*mz.fix ? std::string(": ") + mz.fix : "") + ")";
        logf("skin", "%s: parts %s", utf8Of(path).c_str(), list.c_str());
    }
    for (int k = 0; k < kSpots; k++)
        if (!model->spots[k].empty()) logf("skin", "%s: %zu %s spot(s)", utf8Of(path).c_str(), model->spots[k].size(), kSpotWords[k]);
    return model;
}

// the model `name` (read when first asked for, again when its file changed); null when there is none
std::shared_ptr<Model> modelOf(const std::string& name) {
    const fs::path* file = nullptr;
    if (const auto f = s_files.find(name); f != s_files.end()) file = &f->second;
    else if (const auto e = s_external.find(name); e != s_external.end()) file = &e->second;  // (addExternal: the RS1 crafts)
    if (!file) {
        static std::set<std::string> logged;
        if (logged.insert(name).second) rt::lua::log("models: no objects\\models\\%s.glb", name.c_str());
        return nullptr;
    }
    // the file's time, once a second at most: every draw of every model asks (a file system call each time cost a map
    // with a few dozen skinned objects several ms a frame)
    Cached& c = s_cache[name];
    const auto now = std::chrono::steady_clock::now();
    if (c.path == *file && now - c.checked < std::chrono::seconds(1)) return c.model;
    std::error_code ec;
    const fs::file_time_type t = fs::last_write_time(*file, ec);
    c.checked = now;
    if (c.path == *file && c.time == t) return c.model;
    c.path = *file, c.time = t;
    std::string why;
    c.model = loadGlb(*file, why);
    if (!c.model) rt::lua::log("models: %s: %s", utf8Of(*file).c_str(), why.c_str());
    return c.model;
}

// drops the projectiles that are gone; one whose place a new object of the same kind took gets its game model back
void prune() {
    std::erase_if(s_attached, [](const Attached& a) {
        if (guestPtr(a.obj) && rd32(a.obj + 0x80) == a.vt && rd32(a.obj + 0x14) == a.handle) return false;
        if (guestPtr(a.obj) && rd32(a.obj + 0x80) == a.vt) worldspawn::setHidden(a.obj, false);
        return true;
    });
}

// drops the player skin once its craft is not the player's any more (craft swap, respawn: a new object) or is gone
void prunePlayer() {
    if (!s_player) return;
    const Attached& a = *s_player;
    if (guestPtr(a.obj) && rd32(a.obj + 0x80) == a.vt && rd32(a.obj + 0x14) == a.handle && rd32(gaddr::kPlayer) == a.obj) return;
    rt::lua::log("models: player skin dropped (craft %08X is not the player's any more)", a.obj);
    s_player.reset();
}

// an Attached for obj: ModelRotate x ModelScale, Spin, offset (attach and attachPlayer)
Attached makeAttached(u32 obj, const objects::ModelRef& ref, std::shared_ptr<Model> model) {
    Attached a;
    a.obj = obj, a.handle = rd32(obj + 0x14), a.vt = rd32(obj + 0x80), a.model = std::move(model), a.name = ref.name;
    // ModelRotate: x, then y, then z (degrees, the model's own axes), times ModelScale
    const double k = 3.14159265358979 / 180.0;
    const double cx = std::cos(ref.rot[0] * k), sx = std::sin(ref.rot[0] * k), cy = std::cos(ref.rot[1] * k), sy = std::sin(ref.rot[1] * k),
                 cz = std::cos(ref.rot[2] * k), sz = std::sin(ref.rot[2] * k);
    const double rx[9] = {1, 0, 0, 0, cx, -sx, 0, sx, cx}, ry[9] = {cy, 0, sy, 0, 1, 0, -sy, 0, cy}, rz[9] = {cz, -sz, 0, sz, cz, 0, 0, 0, 1};
    double t[9], r[9];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            t[i * 3 + j] = 0;
            for (int q = 0; q < 3; q++) t[i * 3 + j] += ry[i * 3 + q] * rx[q * 3 + j];
        }
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) {
            r[i * 3 + j] = 0;
            for (int q = 0; q < 3; q++) r[i * 3 + j] += rz[i * 3 + q] * t[q * 3 + j];
        }
    for (int i = 0; i < 9; i++) a.m[i] = float(r[i] * ref.scale);
    a.spin = float(ref.spin * k);
    for (int c = 0; c < 3; c++) a.off[c] = float(ref.offset[c]);
    a.born = std::chrono::steady_clock::now();
    return a;
}

// ---- skins (custom entity models: any object wears a .glb, its parts posed) ----

using Pose = std::array<float, 12>;  // model space -> model space: v' = r v + t (r 3 x 3 row major, then t)
struct Skin {
    Attached a;            // the object, the model, the turn / scale / offset (no spin)
    SkinOpts opts;
    std::map<std::string, std::array<float, 3>> parts;  // setSkinPart: node name or part word (lower case) -> yaw, pitch, roll (rad)
    size_t nextMuzzle = 0;
    bool hasAim[2] = {false, false};  // setHostAim: a host with a head of its own (a walker): its yaw, pitch (radians)
    float aim[2] = {0, 0};
    bool hasHealth = false;  // its health +0xE4 (s32, world.get_health's) was above 0 when it put the skin on
    bool flies = false;      // a starship class: shot down it tumbles on with no health left, still whole
};
// a skinned object is dead: flag +0 & 2, or its health +0xE4 down to 0 (a Hoth turret stays as a smoking wreck; a ship
// going down is drawn until it is gone)
bool skinDead(const Skin& k) { return (rd32(k.a.obj) & 2u) || (k.hasHealth && !k.flies && s32(rd32(k.a.obj + 0xE4)) <= 0); }
// the model a dead skin shows: its settings file's DeadModel ("" <name>_dead when there is one; "none" nothing)
std::string deadModelOf(const std::string& model) {
    const std::string d = msettings::get(model).deadModel;
    if (d == "none") return {};
    if (!d.empty()) return exists(d) ? d : std::string();
    return exists(model + "_dead") ? model + "_dead" : std::string();
}
std::vector<Skin> s_skins;

std::string lower(std::string v) {
    for (char& ch : v) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return v;
}
Skin* skinFor(u32 obj) {
    for (Skin& k : s_skins)
        if (k.a.obj == obj) return &k;
    return nullptr;
}
bool skinLive(const Skin& k) {
    const Attached& a = k.a;
    return guestPtr(a.obj) && rd32(a.obj + 0x80) == a.vt && rd32(a.obj + 0x14) == a.handle;
}
// drops the skins whose object is gone (a new object in its place: its own draw back)
void pruneSkins() {
    std::erase_if(s_skins, [](const Skin& k) {
        if (skinLive(k)) return false;
        if (guestPtr(k.a.obj) && rd32(k.a.obj + 0x80) == k.a.vt) worldspawn::setDrawSkipped(k.a.obj, false);
        logf("skin", "%s dropped (object %08X is gone)", k.opts.model.c_str(), k.a.obj);
        return true;
    });
}
// the object's model -> world: toWorld (3 x 3 row major) and its place (the turn / scale / offset in a.m / a.off)
bool skinFrame(const Attached& a, float toWorld[9], float pos[3]) {
    float row[3][3];
    for (u32 r = 0; r < 3; r++)  // (a scaled turret's rows are unit while its update runs: its scale is turret::rowScale)
        for (u32 c = 0; c < 3; c++)
            if (!std::isfinite(row[r][c] = pkf(a.obj + 0x84 + r * 12 + c * 4) * turret::rowScale(a.obj, int(r)))) return false;
    for (u32 c = 0; c < 3; c++)
        if (!std::isfinite(pos[c] = pkf(a.obj + 0xA8 + c * 4))) return false;
    for (u32 r = 0; r < 3; r++)
        for (u32 c = 0; c < 3; c++) pos[c] += a.off[r] * row[r][c];
    for (int i = 0; i < 3; i++)
        for (int j = 0; j < 3; j++) toWorld[i * 3 + j] = row[0][i] * a.m[0 * 3 + j] + row[1][i] * a.m[1 * 3 + j] + row[2][i] * a.m[2 * 3 + j];
    return true;
}
// a joint's turn: Lua's (setSkinPart, by its node name, else its part word), else the host's own aim (a turret: "_head"
// yaw = its turn +0x244, "_barrel" pitch = its tilt +0x248, radians); false: none
bool jointAngles(const Skin& k, const Joint& j, u32 obj, float ypr[3]) {
    if (!k.parts.empty()) {
        auto it = k.parts.find(lower(j.name));
        if (it == k.parts.end()) it = k.parts.find(partWord(j.kind));
        if (it != k.parts.end()) {
            for (int i = 0; i < 3; i++) ypr[i] = it->second[i];
            return true;
        }
    }
    if (j.kind != kPartHead && j.kind != kPartBarrel) return false;
    if (!turret::isTurret(obj)) {  // (a walker: its head joints, setHostAim)
        const int i = j.kind == kPartHead ? 0 : 1;
        if (!k.hasAim[i]) return false;
        ypr[0] = i == 0 ? k.aim[0] : 0.f, ypr[1] = i == 1 ? k.aim[1] : 0.f, ypr[2] = 0;
        return true;
    }
    const float v = pkf(obj + (j.kind == kPartHead ? 0x244 : 0x248));
    if (!std::isfinite(v)) return false;
    ypr[0] = j.kind == kPartHead ? v : 0.f, ypr[1] = j.kind == kPartBarrel ? v : 0.f, ypr[2] = 0;
    return true;
}
// every joint's pose (parents first): its turn yaw round its own Y, pitch round its X (+: its nose up), roll round its
// Z, all through its pivot, on top of its parent's. Empty: nothing turned
void jointPoses(const Model& m, const Skin& k, std::vector<Pose>& out) {
    out.clear();
    bool any = false;
    std::vector<Pose> poses(m.joints.size());
    for (size_t ji = 0; ji < m.joints.size(); ji++) {
        const Joint& j = m.joints[ji];
        Pose g{1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0};
        if (j.parent >= 0) g = poses[size_t(j.parent)];
        float ypr[3];
        if (jointAngles(k, j, k.a.obj, ypr) && (ypr[0] != 0 || ypr[1] != 0 || ypr[2] != 0)) {
            any = true;
            const float cy = std::cos(ypr[0]), sy = std::sin(ypr[0]), cp = std::cos(-ypr[1]), sp = std::sin(-ypr[1]),
                        cr = std::cos(ypr[2]), sr = std::sin(ypr[2]);
            const float ry[9] = {cy, 0, sy, 0, 1, 0, -sy, 0, cy}, rx[9] = {1, 0, 0, 0, cp, -sp, 0, sp, cp}, rz[9] = {cr, -sr, 0, sr, cr, 0, 0, 0, 1};
            const auto mm = [](const float* a, const float* b, float* o) {
                for (int r = 0; r < 3; r++)
                    for (int c = 0; c < 3; c++) o[r * 3 + c] = a[r * 3] * b[c] + a[r * 3 + 1] * b[3 + c] + a[r * 3 + 2] * b[6 + c];
            };
            float t1[9], loc[9], at[9], t2[9], mj[9];
            mm(ry, rx, t1), mm(t1, rz, loc);  // (its own axes)
            for (int r = 0; r < 3; r++)
                for (int c = 0; c < 3; c++) at[r * 3 + c] = j.ax[c * 3 + r];  // (A transposed)
            mm(j.ax, loc, t2), mm(t2, at, mj);  // (model space: A R A^T)
            float tj[3];  // (round the pivot: p - M p)
            for (int r = 0; r < 3; r++) tj[r] = j.pivot[r] - (mj[r * 3] * j.pivot[0] + mj[r * 3 + 1] * j.pivot[1] + mj[r * 3 + 2] * j.pivot[2]);
            Pose n;
            for (int r = 0; r < 3; r++) {
                for (int c = 0; c < 3; c++) n[size_t(r * 3 + c)] = g[size_t(r * 3)] * mj[c] + g[size_t(r * 3 + 1)] * mj[3 + c] + g[size_t(r * 3 + 2)] * mj[6 + c];
                n[size_t(9 + r)] = g[size_t(r * 3)] * tj[0] + g[size_t(r * 3 + 1)] * tj[1] + g[size_t(r * 3 + 2)] * tj[2] + g[size_t(9 + r)];
            }
            g = n;
        }
        poses[ji] = g;
    }
    if (any) out = std::move(poses);
}
void applyPose(const std::vector<Pose>& poses, int joint, const float v[3], float out[3], bool dir) {
    if (joint < 0 || size_t(joint) >= poses.size()) {
        for (int r = 0; r < 3; r++) out[r] = v[r];
        return;
    }
    const Pose& g = poses[size_t(joint)];
    for (int r = 0; r < 3; r++) out[r] = g[size_t(r * 3)] * v[0] + g[size_t(r * 3 + 1)] * v[1] + g[size_t(r * 3 + 2)] * v[2] + (dir ? 0.f : g[size_t(9 + r)]);
}

}  // namespace

void setFiles(const std::map<std::string, fs::path>& files) { s_files = files; }
bool exists(const std::string& name) { return s_files.count(name) != 0 || s_external.count(name) != 0; }
std::filesystem::path fileOf(const std::string& name) {
    if (const auto f = s_files.find(name); f != s_files.end()) return f->second;
    if (const auto f = s_external.find(name); f != s_external.end()) return f->second;
    return {};
}
std::vector<std::string> names() {
    std::set<std::string> all;
    for (const auto& [n, p] : s_files) all.insert(n);
    for (const auto& [n, p] : s_external) all.insert(n);
    return {all.begin(), all.end()};
}
bool info(const std::string& name, Info& out, std::string& why) {
    if (!exists(name)) return why = "no objects\\models\\" + name + ".glb", false;
    const std::shared_ptr<Model> m = modelOf(name);
    if (!m) return why = "it can't be read (lua.log says why)", false;
    out.triangles = int(m->triangles), out.parts = int(m->parts.size()), out.textures = int(m->textures.size());
    out.radius = m->radius, out.bottom = m->bottom, out.top = m->top;
    return true;
}
bool quickTop(const std::string& name, float& top) {
    const fs::path* file = nullptr;
    if (const auto f = s_files.find(name); f != s_files.end()) file = &f->second;
    else if (const auto e = s_external.find(name); e != s_external.end()) file = &e->second;
    if (!file) return false;
    std::ifstream f(*file, std::ios::binary);
    u32 head[5] = {};
    if (!f.read(reinterpret_cast<char*>(head), sizeof head) || head[0] != 0x46546C67u || head[4] != 0x4E4F534Au) return false;
    std::string text(head[3], '\0');
    if (!f.read(text.data(), std::streamsize(text.size()))) return false;
    const json j = json::parse(text, nullptr, false);
    if (j.is_discarded() || !j.contains("meshes") || !j.contains("accessors")) return false;
    bool any = false;
    for (const json& m : j["meshes"])
        for (const json& pr : m.value("primitives", json::array())) {
            const size_t a = pr.value("attributes", json::object()).value("POSITION", size_t(-1));
            if (a >= j["accessors"].size()) continue;
            const json& mx = j["accessors"][a].value("max", json::array());
            if (mx.size() < 2 || !mx[1].is_number()) continue;
            const float y = mx[1].get<float>();
            top = any ? std::max(top, y) : y, any = true;
        }
    return any;
}
void addExternal(const std::string& name, const fs::path& path) { s_external[name] = path; }
std::shared_ptr<const std::vector<float>> collision(const std::string& name, bool* fromNode) {
    const std::shared_ptr<Model> m = exists(name) ? modelOf(name) : nullptr;
    if (!m || m->collision.empty()) return nullptr;
    // its settings file's Collision (model_settings.h): auto = the collision parts when it has any, else the box
    using C = msettings::Collision;
    const C mode = msettings::get(name).collision;
    if (mode == C::None) return nullptr;
    const bool box = mode == C::Box || (mode == C::Auto && !m->collisionNode);
    if (fromNode) *fromNode = !box && m->collisionNode;
    // (shares the model: a new pointer when the file changed)
    return std::shared_ptr<const std::vector<float>>(m, box ? &m->box : &m->collision);
}
bool markers(const std::string& name, std::vector<Marker>& out, float lo[3], float hi[3]) {
    out.clear();
    const std::shared_ptr<Model> m = exists(name) ? modelOf(name) : nullptr;
    if (!m) return false;
    out = m->lights;
    for (int k = 0; k < 3; k++) lo[k] = m->lo[k], hi[k] = m->hi[k];
    return true;
}

void clear() {
    for (const Attached& a : s_attached)
        if (guestPtr(a.obj) && rd32(a.obj + 0x80) == a.vt) worldspawn::setHidden(a.obj, false);
    s_attached.clear();
    s_player.reset();
    s_fx.clear();
}

void levelChanged(int level) {
    static int shown = -2;
    if (level == shown) return;
    shown = level;
    gfx::residentFreeAll();
}

bool attachPlayer(u32 craft, const objects::ModelRef& ref) {
    if (ref.name.empty() || !guestPtr(craft)) return false;
    std::shared_ptr<Model> model = modelOf(ref.name);
    if (!model) return false;
    s_player = makeAttached(craft, ref, std::move(model));  // (no setHidden: see s_player)
    rt::lua::log("models: %s on the player craft %08X (scale %.2f, offset %.2f %.2f %.2f)", ref.name.c_str(), craft, ref.scale, ref.offset[0],
                 ref.offset[1], ref.offset[2]);
    return true;
}
void detachPlayer() { s_player.reset(); }
int playerMuzzles(u32 craft) {
    prunePlayer();
    return s_player && s_player->obj == craft && s_player->model ? int(s_player->model->muzzles.size()) : 0;
}
bool playerSkinned(u32 craft) {
    prunePlayer();
    return s_player && s_player->obj == craft;
}

bool setSkin(u32 obj, const SkinOpts& o, std::string& why) {
    if (!guestPtr(obj) || !guestPtr(rd32(obj + 0x80))) return why = "not an object", false;
    if (!exists(o.model)) return why = "no objects\\models\\" + o.model + ".glb", false;
    std::shared_ptr<Model> model = modelOf(o.model);
    if (!model) return why = o.model + ".glb can't be read (lua.log says why)", false;
    pruneSkins();
    Skin* k = skinFor(obj);
    if (!k && s_skins.size() >= kMaxSkins) return why = "too many skins (" + std::to_string(kMaxSkins) + ")", false;
    objects::ModelRef ref;
    ref.name = o.model, ref.scale = o.scale;
    for (int i = 0; i < 3; i++) ref.rot[i] = o.turn[i], ref.offset[i] = o.offset[i];
    Skin n;
    n.a = makeAttached(obj, ref, std::move(model));
    n.opts = o;
    n.hasHealth = s32(rd32(obj + 0xE4)) > 0;
    n.flies = objects::classGroup(track::objectClass(obj)) == "starship";
    if (k) n.parts = std::move(k->parts), *k = std::move(n);
    else s_skins.push_back(std::move(n));
    worldspawn::setDrawSkipped(obj, o.hideHost);
    const Model& m = *skinFor(obj)->a.model;
    logf("skin", "%s on object %08X (vt %08X): scale %.2f, %zu joint(s), %zu muzzle(s), host %s", o.model.c_str(), obj, rd32(obj + 0x80),
         o.scale, m.joints.size(), m.muzzles.size(), o.hideHost ? "not drawn" : "drawn too");
    return true;
}
void dropSkin(u32 obj) {
    if (!skinFor(obj)) return;
    std::erase_if(s_skins, [&](const Skin& k) { return k.a.obj == obj; });
    worldspawn::setDrawSkipped(obj, false);
    logf("skin", "object %08X: skin dropped", obj);
}
bool skinOf(u32 obj, SkinOpts& out) {
    pruneSkins();
    const Skin* k = skinFor(obj);
    if (!k) return false;
    out = k->opts;
    return true;
}
bool setSkinPart(u32 obj, const std::string& part, const float* ypr, std::string& why) {
    pruneSkins();
    Skin* k = skinFor(obj);
    if (!k) return why = "no skin on it", false;
    const std::string key = lower(part);
    bool found = false;
    for (const Joint& j : k->a.model->joints) found = found || lower(j.name) == key || partWord(j.kind) == key;
    if (!found) return why = k->opts.model + " has no part \"" + part + "\" (a _base / _head / _barrel node, or base / head / barrel)", false;
    if (ypr) k->parts[key] = {ypr[0], ypr[1], ypr[2]};
    else k->parts.erase(key);
    return true;
}
bool skinPart(u32 obj, const std::string& part, float ypr[3], bool& own) {
    pruneSkins();
    const Skin* k = skinFor(obj);
    if (!k) return false;
    const std::string key = lower(part);
    for (const Joint& j : k->a.model->joints) {
        if (lower(j.name) != key && partWord(j.kind) != key) continue;
        own = k->parts.count(lower(j.name)) || k->parts.count(partWord(j.kind));
        if (!jointAngles(*k, j, obj, ypr)) ypr[0] = ypr[1] = ypr[2] = 0;
        return true;
    }
    return false;
}
namespace {
bool spotMatrix(const Skin& k, const Muzzle& mz, bool aimed, float out[12]);
bool muzzleMatrix(const Skin& k, size_t i, float out[12]);
}
std::vector<SkinNode> skinNodes(u32 obj) {
    std::vector<SkinNode> out;
    pruneSkins();
    const Skin* k = skinFor(obj);
    float toWorld[9], pos[3];
    if (!k || !skinFrame(k->a, toWorld, pos)) return out;
    const Model& m = *k->a.model;
    std::vector<Pose> poses;
    jointPoses(m, *k, poses);
    const auto place = [&](int joint, const float p[3], const float d[3], SkinNode& n) {
        float mp[3], md[3];
        applyPose(poses, joint, p, mp, false), applyPose(poses, joint, d, md, true);
        float l = 0;
        for (int r = 0; r < 3; r++) {
            n.pos[r] = pos[r] + toWorld[r * 3] * mp[0] + toWorld[r * 3 + 1] * mp[1] + toWorld[r * 3 + 2] * mp[2];
            n.dir[r] = toWorld[r * 3] * md[0] + toWorld[r * 3 + 1] * md[1] + toWorld[r * 3 + 2] * md[2];
            l += n.dir[r] * n.dir[r];
        }
        l = std::sqrt(l);
        for (float& v : n.dir) v = l > 1e-8f ? v / l : 0.f;
    };
    for (size_t i = 0; i < m.joints.size(); i++) {
        const Joint& j = m.joints[i];
        SkinNode n;
        n.name = j.name, n.kind = partWord(j.kind);
        const float z[3] = {j.ax[2], j.ax[5], j.ax[8]};
        place(int(i), j.pivot, z, n);
        out.push_back(std::move(n));
    }
    for (size_t i = 0; i < m.muzzles.size(); i++) {  // (as its shots take it: muzzleMatrix)
        const Muzzle& mz = m.muzzles[i];
        SkinNode n;
        n.name = mz.name, n.kind = "muzzle";
        float mx[12];
        if (muzzleMatrix(*k, i, mx)) {
            for (int r = 0; r < 3; r++) n.pos[r] = mx[9 + r], n.dir[r] = mx[6 + r];
        } else {
            const float z[3] = {mz.ax[2], mz.ax[5], mz.ax[8]};
            place(mz.joint, mz.pos, z, n);
        }
        out.push_back(std::move(n));
    }
    for (size_t i = 0; i < m.lights.size(); i++) {
        SkinNode n;
        n.name = m.lights[i].name, n.kind = m.lights[i].kind == 2 ? "glow" : "light", n.radius = m.lights[i].radius;
        place(i < m.lightJoint.size() ? m.lightJoint[i] : -1, m.lights[i].pos, m.lights[i].dir, n);
        out.push_back(std::move(n));
    }
    for (int s = 0; s < kSpots; s++)
        for (const Muzzle& mz : m.spots[s]) {
            float mx[12];
            if (!spotMatrix(*k, mz, false, mx)) continue;
            SkinNode n;
            n.name = mz.name, n.kind = kSpotWords[s];
            for (int r = 0; r < 3; r++) n.pos[r] = mx[9 + r], n.dir[r] = mx[6 + r];
            out.push_back(std::move(n));
        }
    return out;
}
namespace {
// the player craft skin's "_light" / "_glow" markers in the world as they sit, no joints (toWorld, pos: its skinFrame)
std::vector<SkinNode> playerLights(const float toWorld[9], const float pos[3]) {
    std::vector<SkinNode> out;
    for (const Marker& mk : s_player->model->lights) {
        SkinNode n;
        n.name = mk.name, n.kind = mk.kind == 2 ? "glow" : "light", n.radius = mk.radius;
        float d = 0;
        for (int r = 0; r < 3; r++) {
            n.pos[r] = pos[r] + toWorld[r * 3] * mk.pos[0] + toWorld[r * 3 + 1] * mk.pos[1] + toWorld[r * 3 + 2] * mk.pos[2];
            n.dir[r] = toWorld[r * 3] * mk.dir[0] + toWorld[r * 3 + 1] * mk.dir[1] + toWorld[r * 3 + 2] * mk.dir[2];
            d += n.dir[r] * n.dir[r];
        }
        d = std::sqrt(d);
        for (float& v : n.dir) v = d > 1e-8f ? v / d : 0.f;
        out.push_back(std::move(n));
    }
    return out;
}
}  // namespace
bool toObjectAxes(u32 obj, SkinNode& n) {
    float at[3], way[3];
    for (u32 r = 0; r < 3; r++) {  // (its rows, +0x84: its right, up, forward in the world)
        float len = 0, p = 0, d = 0;
        for (u32 c = 0; c < 3; c++) {
            const float a = pkf(obj + 0x84 + r * 12 + c * 4) * turret::rowScale(obj, int(r));  // (as skinFrame)
            len += a * a, p += a * (n.pos[c] - pkf(obj + 0xA8 + c * 4)), d += a * n.dir[c];
        }
        if (!(len > 1e-8f)) return false;
        at[r] = p / len, way[r] = d / std::sqrt(len);
    }
    std::copy(at, at + 3, n.pos), std::copy(way, way + 3, n.dir);
    return true;
}
SkinLights skinLamps(u32 obj) {
    SkinLights out;
    out.obj = obj;
    std::vector<SkinNode> nodes;
    float toWorld[9], pos[3];
    if (playerSkinned(obj)) {
        if (!s_player->model || !skinFrame(*s_player, toWorld, pos)) return out;
        out.model = s_player->name, nodes = playerLights(toWorld, pos);
    } else {
        pruneSkins();
        const Skin* k = skinFor(obj);
        if (!k) return out;
        out.model = k->opts.model, nodes = skinNodes(obj);
    }
    for (SkinNode& n : nodes)
        if (n.kind == "light" && toObjectAxes(obj, n)) out.nodes.push_back(std::move(n));
    return out;
}
std::vector<SkinLights> skinLights() {
    std::vector<SkinLights> out;
    pruneSkins();
    for (const Skin& k : s_skins) {
        if (!k.a.model || k.a.model->lights.empty() || worldspawn::hidden(k.a.obj) || skinDead(k)) continue;
        float toWorld[9], pos[3];
        if (!skinFrame(k.a, toWorld, pos)) continue;
        SkinLights l;
        l.obj = k.a.obj, l.model = k.opts.model, l.scale = 0;
        for (int j = 0; j < 3; j++)
            l.scale = std::max(l.scale, std::sqrt(toWorld[j] * toWorld[j] + toWorld[3 + j] * toWorld[3 + j] + toWorld[6 + j] * toWorld[6 + j]));
        for (SkinNode& n : skinNodes(k.a.obj))
            if (n.kind == "glow" || n.kind == "light") l.nodes.push_back(std::move(n));
        out.push_back(std::move(l));
    }
    // the player craft's skin (not from the cockpit, where it isn't drawn): its markers as they sit, no joints
    prunePlayer();
    float toWorld[9], pos[3];
    if (s_player && s_player->model && !s_player->model->lights.empty() && !playmode::cockpitView() && skinFrame(*s_player, toWorld, pos)) {
        SkinLights l;
        l.obj = s_player->obj, l.model = s_player->name, l.scale = 0;
        for (int j = 0; j < 3; j++)
            l.scale = std::max(l.scale, std::sqrt(toWorld[j] * toWorld[j] + toWorld[3 + j] * toWorld[3 + j] + toWorld[6 + j] * toWorld[6 + j]));
        l.nodes = playerLights(toWorld, pos);
        out.push_back(std::move(l));
    }
    return out;
}
bool skinned(u32 obj) { return skinFor(obj) != nullptr; }
void setHostAim(u32 obj, int axis, float rad) {
    Skin* k = axis == 0 || axis == 1 ? skinFor(obj) : nullptr;
    if (!k) return;
    k->hasAim[axis] = true, k->aim[axis] = rad;
}
u32 skinnedByHandle(u32 handle) {
    if (!handle) return 0;
    for (const Skin& k : s_skins)
        if (k.a.handle == handle && skinLive(k)) return k.a.obj;
    return 0;
}
bool skinHasMuzzles(u32 obj) {
    const Skin* k = skinFor(obj);
    return k && skinLive(*k) && !skinDead(*k) && !k->a.model->muzzles.empty();
}
namespace {
// a spot of k's model in the world: rows x, y, z (unit), then the place. aimed: a shot's way (below)
bool spotMatrix(const Skin& k, const Muzzle& mz, bool aimed, float out[12]) {
    float toWorld[9], pos[3];
    if (!skinFrame(k.a, toWorld, pos)) return false;
    const Model& m = *k.a.model;
    std::vector<Pose> poses;
    jointPoses(m, k, poses);
    float mp[3];
    applyPose(poses, mz.joint, mz.pos, mp, false);
    for (int r = 0; r < 3; r++) out[9 + r] = pos[r] + toWorld[r * 3] * mp[0] + toWorld[r * 3 + 1] * mp[1] + toWorld[r * 3 + 2] * mp[2];
    for (int c = 0; c < 3; c++) {  // (rows: its x, y, z axes in the world, unit)
        const float a[3] = {mz.ax[c], mz.ax[3 + c], mz.ax[6 + c]};
        float ma[3], l = 0;
        applyPose(poses, mz.joint, a, ma, true);
        for (int r = 0; r < 3; r++) {
            out[c * 3 + r] = toWorld[r * 3] * ma[0] + toWorld[r * 3 + 1] * ma[1] + toWorld[r * 3 + 2] * ma[2];
            l += out[c * 3 + r] * out[c * 3 + r];
        }
        l = std::sqrt(l);
        if (!(l > 1e-8f)) return false;
        for (int r = 0; r < 3; r++) out[c * 3 + r] /= l;
    }
    if (!aimed) return true;
    // no "_barrel" to tilt it: its shot's way takes the barrel's pitch itself, round its own side axis (the place stays)
    Joint barrel;
    barrel.kind = kPartBarrel;
    float ypr[3];
    if (std::none_of(m.joints.begin(), m.joints.end(), [](const Joint& j) { return j.kind == kPartBarrel; }) &&
        jointAngles(k, barrel, k.a.obj, ypr) && ypr[1] != 0 && std::isfinite(ypr[1])) {
        const float cp = std::cos(ypr[1]), sp = std::sin(ypr[1]);
        for (int r = 0; r < 3; r++) {
            const float y = out[3 + r], z = out[6 + r];
            out[3 + r] = y * cp - z * sp, out[6 + r] = z * cp + y * sp;
        }
    }
    return true;
}
// muzzle i of k's skin: its world matrix (skinMuzzle)
bool muzzleMatrix(const Skin& k, size_t i, float out[12]) {
    const std::vector<Muzzle>& all = k.a.model->muzzles;
    return spotMatrix(k, all[i % all.size()], true, out);
}
// the player craft's model as a skin with no joints turned; false: obj is not the craft, or it wears none
bool playerSkin(u32 obj, Skin& out) {
    prunePlayer();
    if (!s_player || s_player->obj != obj || !s_player->model) return false;
    out = Skin{};
    out.a = *s_player;
    return true;
}
// what obj wears: its skin, or the player craft's (as one with no joints turned); false: nothing, or not to be seen now
bool wornSkin(u32 obj, Skin& out) {
    if (const Skin* k = skinFor(obj)) {
        if (!k->a.model || !skinLive(*k) || skinDead(*k) || worldspawn::hidden(obj)) return false;
        return out = *k, true;
    }
    return !playmode::cockpitView() && playerSkin(obj, out);
}
}  // namespace
std::vector<Worn> worn() {
    std::vector<Worn> out;
    pruneSkins();
    for (const Skin& k : s_skins)
        if (Skin w; wornSkin(k.a.obj, w)) out.push_back({k.a.obj, k.opts.model, float(k.opts.scale)});
    if (Skin w; s_player && !skinFor(s_player->obj) && wornSkin(s_player->obj, w)) {
        const float* m = w.a.m;
        out.push_back({w.a.obj, w.a.name, std::sqrt(m[0] * m[0] + m[3] * m[3] + m[6] * m[6])});
    }
    return out;
}
std::vector<std::array<float, 12>> skinSpots(u32 obj, Spot kind) {
    std::vector<std::array<float, 12>> out;
    Skin k;
    if (!wornSkin(obj, k)) return out;
    const Model& m = *k.a.model;
    for (const Muzzle& mz : kind == Spot::Muzzle ? m.muzzles : m.spots[int(kind)])
        if (std::array<float, 12> at; spotMatrix(k, mz, kind == Spot::Muzzle, at.data())) out.push_back(at);
    return out;
}
bool skinMuzzle(u32 obj, float out[12]) {
    Skin* k = skinFor(obj);
    if (!k || !skinLive(*k) || k->a.model->muzzles.empty()) return false;
    return muzzleMatrix(*k, k->nextMuzzle++, out);
}
int skinMuzzleIndex(u32 obj, bool next) {
    const Skin* k = skinFor(obj);
    if (!k || !skinLive(*k) || k->a.model->muzzles.empty()) return -1;
    const size_t n = k->a.model->muzzles.size();
    return int((next ? k->nextMuzzle : k->nextMuzzle + n - 1) % n);
}
bool skinMuzzleAt(u32 obj, int i, float out[12]) {
    if (i < 0) return false;
    const Skin* k = skinFor(obj);
    if (!k) {
        Skin p;
        return playerSkin(obj, p) && !p.a.model->muzzles.empty() && muzzleMatrix(p, size_t(i), out);
    }
    if ( !skinLive(*k) || skinDead(*k) || k->a.model->muzzles.empty()) return false;
    return muzzleMatrix(*k, size_t(i), out);
}

void attach(u32 obj, const objects::ModelRef& ref) {
    if (ref.name.empty() || !guestPtr(obj)) return;
    std::shared_ptr<Model> model = modelOf(ref.name);
    if (!model) return;
    prune();
    if (s_attached.size() >= kMaxAttached) return;
    Attached a = makeAttached(obj, ref, std::move(model));
    worldspawn::setHidden(obj, true);  // (the game's own model)
    s_attached.push_back(std::move(a));
    static std::set<std::string> logged;  // (once a model: it was put on a projectile)
    if (logged.insert(ref.name).second)
        rt::lua::log("models: %s on projectile %08X (scale %.2f, rotate %.0f %.0f %.0f, spin %.0f)", ref.name.c_str(), obj, ref.scale,
                     ref.rot[0], ref.rot[1], ref.rot[2], ref.spin);
}

// a part's triangles in the bridge's stream format (gx_bridge.h ResidentMesh: big-endian XYZ, (normal,) RGBA8, ST); null
// when it has none or more vertices than 16-bit indices reach
static std::shared_ptr<const gfx::ResidentMesh> makeResident(const Part& p, bool nrm) {
    const size_t n = p.pos.size() / 3;
    if (n == 0 || n > 0xFFFF || p.idx.empty() || p.idx.size() % 3 || p.uv.size() < n * 2) return nullptr;
    auto m = std::make_shared<gfx::ResidentMesh>();
    m->nrm = nrm;
    m->vtxCount = u32(n);
    m->vtx.resize(n * (nrm ? 36 : 24));
    u8* o = m->vtx.data();
    const auto put = [&o](u32 v) {
        o[0] = u8(v >> 24), o[1] = u8(v >> 16), o[2] = u8(v >> 8), o[3] = u8(v);
        o += 4;
    };
    const auto putf = [&put](float f) {
        u32 v;
        std::memcpy(&v, &f, 4);
        put(v);
    };
    const bool vcol = p.col.size() >= n * 4, hasNrm = p.nrm.size() >= n * 3;
    for (size_t i = 0; i < n; i++) {
        for (int k = 0; k < 3; k++) putf(p.pos[i * 3 + size_t(k)]);
        if (nrm)
            for (int k = 0; k < 3; k++) putf(hasNrm ? p.nrm[i * 3 + size_t(k)] : 0.f);
        u32 c = 0xFFFFFFFFu;  // (no vertex colours: white, the part's colour comes with the draw)
        if (vcol) {
            c = 0;
            for (int k = 0; k < 4; k++) c |= u32(std::clamp(p.col[i * 4 + size_t(k)] * 255.f + 0.5f, 0.f, 255.f)) << (24 - 8 * k);
        }
        put(c);
        putf(p.uv[i * 2]);
        putf(p.uv[i * 2 + 1]);
    }
    m->idx.reserve(p.idx.size());
    for (const u32 i : p.idx) {
        if (i >= n) return nullptr;
        m->idx.push_back(u16(i));
    }
    m->key = gfx::newResidentKey();
    return m;
}
// R2_RESIDENT_MESHES=0: every model drawn from the batch's own vertices, as before the resident meshes (a comparison)
static bool residentMeshesOn() {
    static const bool on = [] {
        const char* v = getenv("R2_RESIDENT_MESHES");
        const bool off = v && std::strcmp(v, "0") == 0;
        rt::lua::log("models: resident meshes %s", off ? "off (R2_RESIDENT_MESHES=0)" : "on");
        return !off;
    }();
    return on;
}
static const std::shared_ptr<const gfx::ResidentMesh>& residentPart(const Model& model, size_t part, bool nrm) {
    auto& list = model.resident[nrm ? 1 : 0];
    if (!model.residentMade[nrm ? 1 : 0]) {
        model.residentMade[nrm ? 1 : 0] = true;
        list.assign(model.parts.size(), nullptr);
        for (size_t i = 0; i < model.parts.size(); i++)
            if (!model.parts[i].collisionOnly && !model.parts[i].marker) list[i] = makeResident(model.parts[i], nrm);
    }
    return list[part];
}

// one model into the batches (one per texture): model space -> world = toWorld (3 x 3, row major) x v + pos; the camera's
// eye and rotation rows; foilOpen < 0: no foil turns (else how open the player skin's S-foils are); tint: unlit, the
// part's colour x tint (r, g, b, a 0..1; an effect model), null: lit, x brightness (a placed model's). Batches: one per
// texture, and apart for full bright (emissive) parts. resident: each part a draw of its triangles kept on the GPU
// (gfx::ResidentDraw: only its matrices sent each frame), else (and for a part that has none) its vertices turned here
// (texture, full bright, glow mask file)
using Batches = std::map<std::tuple<const Texture*, bool, std::string>, gfx::MeshBatch>;
// batches given back by meshQueue (the slot each new one took), emptied: their vectors keep their room, so a frame's
// batches grow into memory the frames before already had instead of being allocated (and copied while they grow) anew
static std::vector<gfx::MeshBatch> s_spare;
static void takeSpare(gfx::MeshBatch& b) {
    if (s_spare.empty()) return;
    b = std::move(s_spare.back());
    s_spare.pop_back();
}
static void giveSpare(gfx::MeshBatch& old) {
    if (s_spare.size() >= 32) return;
    gfx::MeshBatch r;
    r.xyz = std::move(old.xyz), r.rgba = std::move(old.rgba), r.st = std::move(old.st);
    r.nrm = std::move(old.nrm), r.lit = std::move(old.lit), r.resident = std::move(old.resident);
    r.xyz.clear(), r.rgba.clear(), r.st.clear(), r.nrm.clear(), r.lit.clear(), r.resident.clear();
    s_spare.push_back(std::move(r));
}
static void addModel(Batches& batches, const Model& model, const float toWorld[9], const float pos[3],
                     const float eye[3], const float rot[9], float foilOpen, const float* tint = nullptr, float brightness = 1.f,
                     const std::vector<Pose>* poses = nullptr, bool resident = false) {
    // the light: the level's sun (world, towards it; none known: from above and a little to the side), ambient 0.45;
    // one-sided: a face turned from the sun gets the ambient only
    float sun[3] = {0.35f, 0.8f, 0.48f};
    if (!lighting::sunDirection(sun)) {
        const float l = std::sqrt(sun[0] * sun[0] + sun[1] * sun[1] + sun[2] * sun[2]);
        for (float& x : sun) x /= l;
    }
    // normals model -> world: toWorld's inverse transpose (cofactors x det's sign: a non-uniform or mirroring scale)
    float nWorld[9];
    {
        const float* t = toWorld;
        const float c0[3] = {t[4] * t[8] - t[5] * t[7], t[5] * t[6] - t[3] * t[8], t[3] * t[7] - t[4] * t[6]};
        const float det = t[0] * c0[0] + t[1] * c0[1] + t[2] * c0[2];
        const float sg = det < 0 ? -1.f : 1.f;
        const float cf[9] = {c0[0], c0[1], c0[2],
                             t[2] * t[7] - t[1] * t[8], t[0] * t[8] - t[2] * t[6], t[1] * t[6] - t[0] * t[7],
                             t[1] * t[5] - t[2] * t[4], t[2] * t[3] - t[0] * t[5], t[0] * t[4] - t[1] * t[3]};
        for (int i = 0; i < 9; i++) nWorld[i] = sg * cf[i];
    }
    float toCam[9], nCam[9], camPos[3];
    for (int i = 0; i < 3; i++) {
        for (int j = 0; j < 3; j++) toCam[i * 3 + j] = rot[i * 3] * toWorld[j] + rot[i * 3 + 1] * toWorld[3 + j] + rot[i * 3 + 2] * toWorld[6 + j];
        for (int j = 0; j < 3; j++) nCam[i * 3 + j] = rot[i * 3] * nWorld[j] + rot[i * 3 + 1] * nWorld[3 + j] + rot[i * 3 + 2] * nWorld[6 + j];
        camPos[i] = rot[i * 3] * (pos[0] - eye[0]) + rot[i * 3 + 1] * (pos[1] - eye[1]) + rot[i * 3 + 2] * (pos[2] - eye[2]);
    }
    float scale = 0;  // (the largest axis scale: the model's radius in the world)
    for (int j = 0; j < 3; j++)
        scale = std::max(scale, std::sqrt(toWorld[j] * toWorld[j] + toWorld[3 + j] * toWorld[3 + j] + toWorld[6 + j] * toWorld[6 + j]));
    const float reach = 200.f + model.radius * scale;
    if (camPos[2] > reach) return;  // (wholly behind the camera)
    // wholly outside the view: a cone of about 127 degrees (wider than any field of view and window shape used) round
    // the view's axis; every vertex is turned here on the CPU, so a model off screen is not worth its triangles
    const float side = 2.f * std::max(-camPos[2], 0.f) + reach;
    if (std::fabs(camPos[0]) > side || std::fabs(camPos[1]) > side) return;
    float sunCam[3];  // (the resident draws' light: towards the sun, camera space)
    for (int i = 0; i < 3; i++) sunCam[i] = rot[i * 3] * sun[0] + rot[i * 3 + 1] * sun[1] + rot[i * 3 + 2] * sun[2];
    {
        const float l = std::sqrt(sunCam[0] * sunCam[0] + sunCam[1] * sunCam[1] + sunCam[2] * sunCam[2]);
        if (l > 1e-8f)
            for (float& x : sunCam) x /= l;
    }
    for (size_t pi = 0; pi < model.parts.size(); pi++) {
        const Part& p = model.parts[pi];
        if (p.collisionOnly || p.marker) continue;  // (a collision mesh, a light / glow marker: not drawn)
        float fc = 1, fs = 0;  // (the foil turn: cos, sin)
        if (foilOpen >= 0 && p.foil != 0) {
            const float ang = p.foil * foilOpen * 3.14159265f / 180.f;
            fc = std::cos(ang), fs = std::sin(ang);
        }
        const Texture& tex = p.tex >= 0 ? model.textures[size_t(p.tex)] : model.white;
        const bool bright = !tint && p.emissive >= 0.999f;
        const bool glows = !tint && !p.glowPng.empty();  // (its emission glows: a batch of its own, the mask on it)
        const auto [slot, fresh] = batches.try_emplace({&tex, bright, glows ? p.glowPng : std::string()});
        gfx::MeshBatch& b = slot->second;
        if (fresh) takeSpare(b);
        b.fullBright = bright;
        if (glows && !b.glowMask) {
            b.glowMask = gfx::glow::fileMask(p.glowPng);
            std::copy(p.glowRgb, p.glowRgb + 3, b.glow);
        }
        if (!b.tex) b.tex = tex.gc, b.texW = tex.w, b.texH = tex.h, b.texId = tex.id, b.texLevels = tex.levels;
        if (p.alphaRef && !tint) b.alphaRef = std::max(b.alphaRef, p.alphaRef);  // (cut-out: one texture, one cut-off)
        const bool vcol = !p.col.empty();
        const bool posed = poses && !poses->empty() && p.joint >= 0;  // (a skin's turned part)
        if (resident && residentMeshesOn())
            if (const auto& rm = residentPart(model, pi, !tint)) {
                // model space -> camera: the foil turn (round Z through the pivot), the skin's pose, then the model's place
                float r[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1}, t[3] = {0, 0, 0};  // (v' = r v + t)
                if (fs != 0) {
                    r[0] = fc, r[1] = -fs, r[3] = fs, r[4] = fc;
                    t[0] = p.pivot[0] - (fc * p.pivot[0] - fs * p.pivot[1]);
                    t[1] = p.pivot[1] - (fs * p.pivot[0] + fc * p.pivot[1]);
                }
                if (posed && size_t(p.joint) < poses->size()) {
                    const Pose& g = (*poses)[size_t(p.joint)];
                    float r2[9], t2[3];
                    for (int i = 0; i < 3; i++) {
                        for (int j = 0; j < 3; j++)
                            r2[i * 3 + j] = g[size_t(i * 3)] * r[j] + g[size_t(i * 3 + 1)] * r[3 + j] + g[size_t(i * 3 + 2)] * r[6 + j];
                        t2[i] = g[size_t(i * 3)] * t[0] + g[size_t(i * 3 + 1)] * t[1] + g[size_t(i * 3 + 2)] * t[2] + g[size_t(9 + i)];
                    }
                    std::copy(r2, r2 + 9, r), std::copy(t2, t2 + 3, t);
                }
                gfx::ResidentDraw d;
                d.mesh = rm;
                for (int i = 0; i < 3; i++) {
                    for (int j = 0; j < 3; j++) {
                        d.mtx[i * 4 + j] = toCam[i * 3] * r[j] + toCam[i * 3 + 1] * r[3 + j] + toCam[i * 3 + 2] * r[6 + j];
                        d.nrmMtx[i * 3 + j] = nCam[i * 3] * r[j] + nCam[i * 3 + 1] * r[3 + j] + nCam[i * 3 + 2] * r[6 + j];
                    }
                    d.mtx[i * 4 + 3] = camPos[i] + toCam[i * 3] * t[0] + toCam[i * 3 + 1] * t[1] + toCam[i * 3 + 2] * t[2];
                }
                for (int k = 0; k < 4; k++) d.colour[k] = p.colour[k] * (tint ? tint[k] : 1.f);
                d.emissive = p.emissive, d.brightness = brightness;
                std::copy(sunCam, sunCam + 3, d.sun);
                d.kind = tint ? 2 : vcol ? 1 : 0;
                b.resident.push_back(std::move(d));
                continue;
            }
        {  // room for the part's vertices first (the batches start empty each frame: growing them a value at a time
           // copied every model's arrays over and over)
            const size_t nv = p.idx.size();
            const auto room = [](auto& v, size_t more) {
                if (v.capacity() < v.size() + more) v.reserve(std::max(v.size() + more, v.capacity() * 2));
            };
            room(b.xyz, nv * 3), room(b.rgba, nv), room(b.st, nv * 2);
            if (!tint) room(b.nrm, nv * 3);
            if (!tint && !bright) room(b.lit, nv * 3);
        }
        for (const u32 i : p.idx) {
            const float* v = &p.pos[size_t(i) * 3];
            const float* nv = &p.nrm[size_t(i) * 3];
            float tv[3], tn[3];  // (turned for a foil part)
            if (fs != 0) {
                const float* n0 = nv;
                const float dx = v[0] - p.pivot[0], dy = v[1] - p.pivot[1];
                tv[0] = p.pivot[0] + fc * dx - fs * dy, tv[1] = p.pivot[1] + fs * dx + fc * dy, tv[2] = v[2];
                tn[0] = fc * n0[0] - fs * n0[1], tn[1] = fs * n0[0] + fc * n0[1], tn[2] = n0[2];
                v = tv, nv = tn;
            }
            float pv[3], pn[3];
            if (posed) {
                applyPose(*poses, p.joint, v, pv, false), applyPose(*poses, p.joint, nv, pn, true);
                v = pv, nv = pn;
            }
            for (int r = 0; r < 3; r++) b.xyz.push_back(camPos[r] + toCam[r * 3] * v[0] + toCam[r * 3 + 1] * v[1] + toCam[r * 3 + 2] * v[2]);
            if (!tint) {  // (view space, unit: the lighting engine's per-pixel lights read them; effect models have none)
                float cn[3];
                for (int r = 0; r < 3; r++) cn[r] = nCam[r * 3] * nv[0] + nCam[r * 3 + 1] * nv[1] + nCam[r * 3 + 2] * nv[2];
                const float l = std::sqrt(cn[0] * cn[0] + cn[1] * cn[1] + cn[2] * cn[2]);
                for (int r = 0; r < 3; r++) b.nrm.push_back(l > 1e-8f ? cn[r] / l : 0.f);
            }
            float rgb[3], alpha = p.colour[3];
            if (tint) {  // (an effect model: no light)
                for (int k = 0; k < 3; k++) rgb[k] = p.colour[k] * tint[k];
                alpha *= tint[3];
            } else if (vcol) {  // (baked light in the vertex colours: used as they are, no sun on top)
                const float* c = &p.col[size_t(i) * 4];
                for (int k = 0; k < 3; k++) rgb[k] = p.colour[k] * c[k] * brightness;
                alpha *= c[3];
                b.lit.insert(b.lit.end(), {-1.f, 0.f, 0.f});  // (x the scene light, as before)
            } else {
                const float* n = nv;
                float wn[3];
                for (int r = 0; r < 3; r++) wn[r] = nWorld[r * 3] * n[0] + nWorld[r * 3 + 1] * n[1] + nWorld[r * 3 + 2] * n[2];
                const float l = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
                const float d = l > 1e-8f ? std::max(0.f, (wn[0] * sun[0] + wn[1] * sun[1] + wn[2] * sun[2]) / l) : 0.f;
                if (bright) {  // (full bright: not lit)
                    const float shade = (0.45f + 0.6f * d) * brightness * (1.f - p.emissive) + p.emissive;
                    for (int k = 0; k < 3; k++) rgb[k] = p.colour[k] * shade;
                } else {  // (the bridge lights it: the level's ambient + its sun x d, through the level's light filter)
                    for (int k = 0; k < 3; k++) rgb[k] = p.colour[k];
                    b.lit.insert(b.lit.end(), {d, p.emissive, brightness});
                }
            }
            u32 col = 0;
            for (int c = 0; c < 3; c++) col |= u32(std::clamp(rgb[c] * 255.f + 0.5f, 0.f, 255.f)) << (24 - 8 * c);
            col |= u32(std::clamp(alpha * 255.f + 0.5f, 0.f, 255.f));
            b.rgba.push_back(col);
            b.st.push_back(p.uv[size_t(i) * 2]);
            b.st.push_back(p.uv[size_t(i) * 2 + 1]);
        }
    }
}

bool meshParts(const std::string& name, std::vector<MeshPart>& out, std::string& why) {
    out.clear();
    if (!exists(name)) return why = "no objects\\models\\" + name + ".glb", false;
    const std::shared_ptr<Model> model = modelOf(name);  // (cached; read again when its file changed)
    if (!model) return why = "objects\\models\\" + name + ".glb can't be read (see the log)", false;
    for (const Part& p : model->parts) {
        if (p.collisionOnly || p.marker) continue;
        MeshPart m;
        m.material = p.material, m.pos = p.pos, m.uv = p.uv, m.idx = p.idx;
        m.nrm.resize(p.nrm.size());
        for (size_t i = 0; i + 2 < p.nrm.size(); i += 3) {  // (unit length: a part read without normals has sums)
            const float l = std::sqrt(p.nrm[i] * p.nrm[i] + p.nrm[i + 1] * p.nrm[i + 1] + p.nrm[i + 2] * p.nrm[i + 2]);
            for (size_t k = 0; k < 3; k++) m.nrm[i + k] = l > 1e-8f ? p.nrm[i + k] / l : (k == 2 ? 1.f : 0.f);
        }
        out.push_back(std::move(m));
    }
    if (out.empty()) return why = name + ".glb has no visible triangles", false;
    return true;
}

void setFx(std::vector<Fx> list) { s_fx = std::move(list); }

void draw(bool effects) {
    std::vector<pmodels::Instance> placed;  // (the level's placed models, placed_models.cpp)
    std::vector<const Attached*> list;      // (the projectiles, then the player skin: not from the cockpit, where the game draws)
    static const std::vector<trees::Sprite> kNoSprites;
    const std::vector<trees::Sprite>& sprites = effects ? kNoSprites : trees::sprites();  // (sprite trees, trees.cpp)
    if (effects) {
        if (s_fx.empty()) return;
    } else {
        placed = pmodels::instances();
        if (s_attached.empty() && !s_player && placed.empty() && sprites.empty() && s_skins.empty()) return;
        prune();
        prunePlayer();
        pruneSkins();
        for (const Attached& a : s_attached) list.push_back(&a);
        if (s_player && !playmode::cockpitView()) list.push_back(&*s_player);
        if (list.empty() && placed.empty() && sprites.empty() && s_skins.empty()) return;
    }
    const u32 view = peekGuest32(gaddr::kViewPtr);
    if (!guestPtr(view)) return;
    float eye[3], rot[9];
    for (u32 i = 0; i < 3; i++) eye[i] = bflt(peekGuest32(view + 0x24 + 4 * i));
    for (u32 r = 0; r < 3; r++)
        for (u32 c = 0; c < 3; c++) rot[r * 3 + c] = bflt(peekGuest32(view + 0x74 + r * 16 + c * 4));
    for (float v : eye)
        if (!std::isfinite(v)) return;
    const auto now = std::chrono::steady_clock::now();
    Batches batches;  // (one per texture, full bright parts apart: each is one draw)
    for (const Attached* ap : list) {
        const Attached& a = *ap;
        // the projectile's matrix: rows +0x84 (its left), +0x90 (up), +0x9C (forward), position +0xA8
        float row[3][3], pos[3];
        bool ok = true;
        for (u32 r = 0; r < 3; r++)
            for (u32 c = 0; c < 3; c++) ok = ok && std::isfinite(row[r][c] = pkf(a.obj + 0x84 + r * 12 + c * 4));
        for (u32 c = 0; c < 3; c++) ok = ok && std::isfinite(pos[c] = pkf(a.obj + 0xA8 + c * 4));
        if (!ok) continue;
        for (u32 r = 0; r < 3; r++)  // (ModelRef.offset, along its own axes; 0 for the projectiles)
            for (u32 c = 0; c < 3; c++) pos[c] += a.off[r] * row[r][c];
        // its spin round its forward axis, then the model's own turn and scale
        const float ang = a.spin * std::chrono::duration<float>(now - a.born).count();
        const float cs = std::cos(ang), sn = std::sin(ang);
        float m[9];  // model space -> the projectile's (left, up, forward)
        for (int c = 0; c < 3; c++) {
            m[0 * 3 + c] = cs * a.m[0 * 3 + c] - sn * a.m[1 * 3 + c];
            m[1 * 3 + c] = sn * a.m[0 * 3 + c] + cs * a.m[1 * 3 + c];
            m[2 * 3 + c] = a.m[2 * 3 + c];
        }
        // model space -> world: w = pos + sum_r (m x v)_r row[r]
        float toWorld[9];  // world = toWorld x v
        for (int i = 0; i < 3; i++)
            for (int j = 0; j < 3; j++) toWorld[i * 3 + j] = row[0][i] * m[0 * 3 + j] + row[1][i] * m[1 * 3 + j] + row[2][i] * m[2 * 3 + j];
        // the player skin's foil parts: how open the craft's S-foils are (X-wing +0xC4C, SFoilsAnimate 7FC64BAC's
        // time: 1 open, 0 closed; other crafts: open). Projectiles: no foil turns
        float foilOpen = -1;
        if (s_player && ap == &*s_player) {
            foilOpen = 1;
            if (rd32(a.obj + 0x368) == u32(r2const::playable_crafts::XWING)) {
                const float t = pkf(a.obj + 0xC4C);
                foilOpen = std::isfinite(t) ? std::clamp(t, 0.f, 1.f) : 1.f;
            }
        }
        addModel(batches, *a.model, toWorld, pos, eye, rot, foilOpen, nullptr, 1.f, nullptr, true);
    }
    // the skins: posed (jointPoses), lit as the placed models; not while the object is dead or hidden. The host's draw
    // skip is put back each pass (a play test's Stop clears world_spawn's lists, the skin stays on a level's own object)
    {
        std::vector<Pose> poses;
        for (Skin& k : s_skins) {
            if (k.opts.hideHost) worldspawn::setDrawSkipped(k.a.obj, true);
            if (worldspawn::hidden(k.a.obj)) continue;
            if (std::shared_ptr<Model> fresh = modelOf(k.opts.model); fresh && fresh != k.a.model) k.a.model = std::move(fresh);  // (file changed)
            std::shared_ptr<Model> model = k.a.model;
            if (skinDead(k)) {  // (its dead model, posed as it died; none: nothing)
                const std::string dead = deadModelOf(k.opts.model);
                model = dead.empty() ? nullptr : modelOf(dead);
                if (!model) continue;
            }
            float toWorld[9], pos[3];
            if (!skinFrame(k.a, toWorld, pos)) continue;
            jointPoses(*model, k, poses);
            addModel(batches, *model, toWorld, pos, eye, rot, -1, nullptr, 1.f, &poses, true);
        }
    }
    // a placed "X@low" (rl_import.cpp's low-poly ships) draws its "X@far" sibling, when there is one, past kFarRadii of its
    // radius x graphics.json model_lod_distance (0 "off": never); back to "X@low" only inside 0.85 x that (no flipping
    // back and forth at the line)
    constexpr float kFarRadii = 6.f;
    static std::map<int, bool> farNow;  // (placed model id -> drawn as its "X@far")
    const float lodMul = float(gfxsettings::modelLod());
    for (const pmodels::Instance& i : placed) {
        if (!exists(i.model)) continue;  // (an rl: model still being made)
        std::shared_ptr<Model> model = modelOf(i.model);  // (cached; read again when its file changed)
        if (!model) continue;
        if (lodMul > 0 && i.model.size() > 4 && i.model.compare(i.model.size() - 4, 4, "@low") == 0) {
            const std::string far = i.model.substr(0, i.model.size() - 4) + "@far";
            float scale = 0, d2 = 0;
            for (int j = 0; j < 3; j++) {
                scale = std::max(scale, std::sqrt(i.m[j] * i.m[j] + i.m[3 + j] * i.m[3 + j] + i.m[6 + j] * i.m[6 + j]));
                d2 += (i.pos[j] - eye[j]) * (i.pos[j] - eye[j]);
            }
            bool& isFar = farNow[i.id];
            const float swapAt = kFarRadii * model->radius * scale * lodMul * (isFar ? 0.85f : 1.f);
            isFar = d2 > swapAt * swapAt;
            if (isFar && exists(far))
                if (std::shared_ptr<Model> f = modelOf(far)) model = std::move(f);
        }
        addModel(batches, *model, i.m, i.pos, eye, rot, -1, nullptr, i.brightness, nullptr, true);
    }
    // the sprite trees, in view out to kSpriteFar x ground props (edit mode: farther), in three bands of distance: the near third all of them,
    // the middle half, the far a quarter (Sprite::thin picks which: the same trees every frame), those a little wider to
    // fill the gaps. Over kSpriteVerts vertices a frame the far bands thin out more (then the middle, then the near):
    // the batches go through Aurora's per-frame vertex buffer (10 MiB, shared with the game's own draws), and over it
    // whole draws (trees or anything else) are dropped. BUGS-AND-FIXES 2.149
    if (!sprites.empty() && gfxsettings::groundProps() > 0) {
        constexpr float kSpriteFar = 9000.f;
        constexpr size_t kSpriteVerts = 120000;  // (36 bytes each in the buffer: ~4.1 MiB)
        constexpr float kShare[3] = {1.f, 0.5f, 0.25f};
        // (a custom level in edit mode: out to kSpriteEditFar at least, so the whole map's forest shows while placing it;
        // the vertex budget thins the far bands to fit)
        constexpr float kSpriteEditFar = 40000.f;
        float far = kSpriteFar * float(gfxsettings::groundProps());
        if (playmode::editing()) far = std::max(far, kSpriteEditFar);
        struct Seen {
            u32 i;
            u8 band;
        };
        static std::vector<Seen> seen;
        seen.clear();
        std::shared_ptr<Model> model;
        const std::string* modelName = nullptr;
        size_t modelVerts = 0;  // (the model's drawn vertices)
        const auto lookUp = [&](const trees::Sprite& sp) {
            if (modelName && *modelName == sp.model) return;  // (one look-up a model)
            modelName = &sp.model;
            model = exists(sp.model) ? modelOf(sp.model) : nullptr;
            modelVerts = 0;
            if (model)
                for (const Part& p : model->parts)
                    if (!p.collisionOnly && !p.marker) modelVerts += p.idx.size();
        };
        double inBand[3] = {};  // (the vertices of every tree in view, a band)
        for (u32 i = 0; i < u32(sprites.size()); i++) {
            const trees::Sprite& sp = sprites[i];
            lookUp(sp);
            if (!model) continue;
            const float d[3] = {sp.pos[0] - eye[0], sp.pos[1] - eye[1], sp.pos[2] - eye[2]};
            const float r = model->radius * sp.size;
            const float cz = rot[6] * d[0] + rot[7] * d[1] + rot[8] * d[2];  // (camera space z: in front is negative)
            if (cz > r) continue;                                            // (behind)
            if (-cz > far + r) continue;                                     // (too far)
            const float cx = rot[0] * d[0] + rot[1] * d[1] + rot[2] * d[2];
            const float cy = rot[3] * d[0] + rot[4] * d[1] + rot[5] * d[2];
            const float side = 1.6f * std::max(-cz, 0.f) + r;  // (about a 116 deg cone, wider than any FOV used)
            if (std::fabs(cx) > side || std::fabs(cy) > side) continue;
            const u8 b = -cz < far / 3.f ? 0 : -cz < far * 2.f / 3.f ? 1 : 2;
            inBand[b] += double(modelVerts);
            seen.push_back({i, b});
        }
        // each band's share: the defaults, cut from the far band in over the budget; it comes down at once and goes
        // back up slowly (a tree on the line doesn't flicker as the count in view changes), in 1/256 steps
        static float s_share[3] = {1.f, 0.5f, 0.25f};
        float want[3] = {kShare[0], kShare[1], kShare[2]};
        double need = inBand[0] * want[0] + inBand[1] * want[1] + inBand[2] * want[2];
        for (int b = 2; b >= 0 && need > double(kSpriteVerts); b--) {
            if (inBand[b] <= 0) continue;
            const double cut = std::min(double(want[b]) * inBand[b], need - double(kSpriteVerts));
            want[b] = float(std::max(0.0, want[b] - cut / inBand[b]));
            need -= cut;
        }
        u32 keepUnder[3];
        float widen[3];
        for (int b = 0; b < 3; b++) {
            s_share[b] = want[b] < s_share[b] ? want[b] : std::min(want[b], s_share[b] + 0.004f);
            keepUnder[b] = u32(std::floor(s_share[b] * 256.f));
            widen[b] = 1.f + 0.45f * (1.f - std::sqrt(std::max(s_share[b], 1.f / 256.f)));  // (a quarter: x 1.22)
        }
        size_t used = 0, dropped = 0;  // (the hard stop: the shares are only a guess per tree)
        for (int b = 0; b < 3; b++)
            for (const Seen& v : seen) {
                if (v.band != b) continue;
                const trees::Sprite& sp = sprites[v.i];
                if (sp.thin >= keepUnder[b]) continue;
                lookUp(sp);
                if (used + modelVerts > kSpriteVerts) {
                    dropped++;
                    continue;
                }
                used += modelVerts;
                float m[9];
                std::copy(sp.m, sp.m + 9, m);
                for (const int k : {0, 2, 6, 8}) m[k] *= widen[b];  // (the width axes: x and z)
                addModel(batches, *model, m, sp.pos, eye, rot, -1);
            }
        static bool budgetLogged = false;
        if (dropped && !budgetLogged) {
            budgetLogged = true;
            rt::lua::log("sprite trees: vertex budget reached (%zu vertices), %zu trees left out this frame", kSpriteVerts,
                         dropped);
        }
        static bool thinLogged = false;
        if (!thinLogged && s_share[2] < kShare[2] * 0.5f) {
            thinLogged = true;
            rt::lua::log("sprite trees: %zu in view, thinned to fit (shares near %.2f, middle %.2f, far %.2f)", seen.size(),
                         s_share[0], s_share[1], s_share[2]);
        }
    }
    static bool drawnOnce = false;  // (the first pass that draws one: where it is from the camera)
    if (!drawnOnce && !batches.empty() && !list.empty()) {
        drawnOnce = true;
        const Attached& a = *list.front();
        float d2 = 0;
        for (u32 c = 0; c < 3; c++) d2 += (pkf(a.obj + 0xA8 + c * 4) - eye[c]) * (pkf(a.obj + 0xA8 + c * 4) - eye[c]);
        rt::lua::log("models: first drawn, %zu batch(es), %.0f units from the camera", batches.size(), std::sqrt(d2));
    }
    Batches fxBatches[2];  // (the effect models, in their own pass after the solid ones: alpha blended, added)
    for (const Fx& f : s_fx) {
        if (!effects) break;
        const std::shared_ptr<Model> model = modelOf(f.model);
        if (!model) continue;
        float m[9];
        std::copy(f.m, f.m + 9, m);
        if (f.face > 0) {  // (camera-facing: the view's right and up rows, turned by f.turn in their plane)
            const float c = std::cos(f.turn), s = std::sin(f.turn);
            for (int i = 0; i < 3; i++) {
                m[i * 3] = (c * rot[i] + s * rot[3 + i]) * f.face;
                m[i * 3 + 1] = (c * rot[3 + i] - s * rot[i]) * f.face;
                m[i * 3 + 2] = rot[6 + i] * f.face;
            }
        }
        addModel(fxBatches[f.add ? 1 : 0], *model, m, f.pos, eye, rot, -1, f.rgba, 1.f, nullptr, true);
    }
    for (int k = 0; k < 2; k++)
        for (auto& [tex, b] : fxBatches[k]) b.fx = u8(k + 1);
    for (auto* all : {&batches, &fxBatches[0], &fxBatches[1]})
        for (auto& [tex, b] : *all) {
            if (b.rgba.empty() && b.resident.empty()) continue;
            b.levelLight = env::active();
            const u32 n = gfx::meshQueue(std::move(b));
            giveSpare(b);  // (b: the batch whose slot it took)
            wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the weather's marker)
            wr32(0xCC008000, 0x7E000000u | gfx::kMeshMagic | n);
        }
}

bool readPng(const u8* data, size_t size, std::vector<u8>& rgba, u32& w, u32& h) { return decodePng(data, size, rgba, w, h); }
}  // namespace rt::wmodels
