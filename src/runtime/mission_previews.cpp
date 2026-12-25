// Custom missions' own pictures on the mission select's hologram panels (mission_previews.h).
#include "mission_previews.h"

#include "game_addrs.h"
#include "game_funcs.h"
#include "runtime.h"

#include <png.h>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include <stb_image.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace fs = std::filesystem;

namespace rt::previews {
namespace {

constexpr u32 kSlotFirst = 16;  // the game's own tiles are 0-15
constexpr u32 kMaxPictures = 255 - kSlotFirst;  // (a cell's picture is a byte)
constexpr u32 kW = 640, kH = 480, kTileW = kW / 4, kTileH = kH / 4;  // the mosaic, as the game's video
constexpr u32 kPlaneY = kPreviewTex, kPlaneU = kPlaneY + kW * kH, kPlaneV = kPlaneU + kW * kH / 4;
static_assert(kPlaneV + kW * kH / 4 <= kPreviewTex + kPreviewTexSize);
constexpr u32 kMaxMovieBytes = 64u << 20;
// the movie player (MoviePlayerConstruct? 7FD835A8) at [r13-0x4980]: +0x178 u8 the shown buffer, +0xA8 + 12 x buffer
// its Y / U / V plane pointers, +0x2FC u8 the buffer its texture objects were made for (made again when it differs)
constexpr gaddr::GameAddr kPlayerPtr{0x80096420u};  // [r13 - 0x4980 on the USA disc]
constexpr u32 kBuffer = 0x178, kPlanes = 0xA8, kTexObjsFor = 0x2FC;
constexpr u32 kPanelSlot = 0xE8;  // OBJProjection: the tile it shows (-1 none)

struct Picture {
    std::string id, path;
    bool movie = false, loaded = false, failed = false;
    int fallback = 0;
    std::vector<u8> file;                         // the movie
    std::vector<std::pair<u32, u32>> frames;      // each frame's JPEG: offset, size
    float fps = 0;
    int shown = -1;                               // the frame in y / u / v
    std::vector<u8> y, u, v;                      // 160 x 120, 80 x 60, 80 x 60
};
std::vector<Picture> s_pics;
struct Tile {
    u32 panel = 0;
    int pic = -1, frame = -1;
};
std::array<Tile, 16> s_tiles;
std::chrono::steady_clock::time_point s_start;

fs::path pathOf(const std::string& u) { return fs::path(std::u8string(u.begin(), u.end())); }

bool readFile(const fs::path& p, std::vector<u8>& out, u32 limit) {
    std::error_code ec;
    const auto size = fs::file_size(p, ec);
    if (ec || size == 0 || size > limit) return false;
    std::ifstream f(p, std::ios::binary);
    out.resize(size_t(size));
    return bool(f.read(reinterpret_cast<char*>(out.data()), std::streamsize(size)));
}

u32 be32(const u8* p) { return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3]; }

// rgb (w x h, 3 bytes a pixel): its middle 4:3 shrunk to 160 x 120 (box filter), as Y / U / V (JPEG's full range)
void toTile(const u8* rgb, int w, int h, Picture& p) {
    int cw = w, ch = h, cx = 0, cy = 0;
    if (w * 3 > h * 4) cw = h * 4 / 3, cx = (w - cw) / 2;
    else ch = w * 3 / 4, cy = (h - ch) / 2;
    std::vector<float> r(kTileW * kTileH), g(r.size()), b(r.size());
    for (u32 ty = 0; ty < kTileH; ty++) {
        const int y0 = cy + int(ty) * ch / int(kTileH), y1 = std::max(y0 + 1, cy + int(ty + 1) * ch / int(kTileH));
        for (u32 tx = 0; tx < kTileW; tx++) {
            const int x0 = cx + int(tx) * cw / int(kTileW), x1 = std::max(x0 + 1, cx + int(tx + 1) * cw / int(kTileW));
            float sr = 0, sg = 0, sb = 0;
            for (int yy = y0; yy < y1; yy++)
                for (int xx = x0; xx < x1; xx++) {
                    const u8* s = rgb + (size_t(yy) * size_t(w) + size_t(xx)) * 3;
                    sr += s[0], sg += s[1], sb += s[2];
                }
            const float n = float((y1 - y0) * (x1 - x0));
            const size_t i = size_t(ty) * kTileW + tx;
            r[i] = sr / n, g[i] = sg / n, b[i] = sb / n;
        }
    }
    const auto clamp8 = [](float f) { return u8(std::clamp(f + 0.5f, 0.f, 255.f)); };
    p.y.resize(kTileW * kTileH), p.u.resize(kTileW * kTileH / 4), p.v.resize(kTileW * kTileH / 4);
    for (size_t i = 0; i < p.y.size(); i++) p.y[i] = clamp8(0.299f * r[i] + 0.587f * g[i] + 0.114f * b[i]);
    for (u32 ty = 0; ty < kTileH / 2; ty++)
        for (u32 tx = 0; tx < kTileW / 2; tx++) {
            float ar = 0, ag = 0, ab = 0;
            for (u32 k = 0; k < 4; k++) {
                const size_t i = size_t(ty * 2 + k / 2) * kTileW + tx * 2 + k % 2;
                ar += r[i] / 4, ag += g[i] / 4, ab += b[i] / 4;
            }
            const size_t o = size_t(ty) * (kTileW / 2) + tx;
            p.u[o] = clamp8(128.f - 0.168736f * ar - 0.331264f * ag + 0.5f * ab);
            p.v[o] = clamp8(128.f + 0.5f * ar - 0.418688f * ag - 0.081312f * ab);
        }
}

bool loadPng(Picture& p) {
    std::vector<u8> file;
    if (!readFile(pathOf(p.path), file, 32u << 20)) return false;
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, file.data(), file.size())) return false;
    img.format = PNG_FORMAT_RGB;
    std::vector<u8> rgb(PNG_IMAGE_SIZE(img));
    if (!png_image_finish_read(&img, nullptr, rgb.data(), 0, nullptr)) {
        png_image_free(&img);
        return false;
    }
    toTile(rgb.data(), int(img.width), int(img.height), p);
    p.shown = 0;
    return true;
}

bool loadMovie(Picture& p) {
    if (!readFile(pathOf(p.path), p.file, kMaxMovieBytes) || p.file.size() < 0x40) return false;
    const u8* d = p.file.data();
    const u32 fpsBits = be32(d + 4), count = be32(d + 0xC);
    std::memcpy(&p.fps, &fpsBits, 4);
    if (!(p.fps > 0.5f && p.fps <= 120.f)) p.fps = 15.f;
    for (size_t off = 0x20; off + 0x20 <= p.file.size() && p.frames.size() < count;) {
        const u32 size = be32(d + off + 4);
        if (size == 0 || off + 0x20 + size > p.file.size()) break;
        p.frames.emplace_back(u32(off + 0x20), size);
        off += 0x20 + size;
    }
    return !p.frames.empty();
}

// one movie frame: its JPEG made standard (every FF in the scan data written FF 00), decoded, shrunk into the tile
bool decodeFrame(Picture& p, int frame) {
    const auto [off, size] = p.frames[size_t(frame)];
    const u8* j = p.file.data() + off;
    size_t sos = 0;
    while (sos + 4 <= size && !(j[sos] == 0xFF && j[sos + 1] == 0xDA)) sos++;
    if (sos + 4 > size) return false;
    const size_t scan = sos + 2 + (size_t(j[sos + 2]) << 8 | j[sos + 3]);
    if (scan + 2 > size) return false;
    size_t end = size;  // (the EOI marker, if the data ends with one)
    while (end >= scan + 2 && !(j[end - 2] == 0xFF && j[end - 1] == 0xD9)) end--;
    end = end >= scan + 2 ? end - 2 : size;
    std::vector<u8> jpg(j, j + scan);
    jpg.reserve(size + size / 64 + 2);
    for (size_t i = scan; i < end; i++) {
        jpg.push_back(j[i]);
        if (j[i] == 0xFF) jpg.push_back(0);
    }
    jpg.push_back(0xFF), jpg.push_back(0xD9);
    int w = 0, h = 0, comp = 0;
    u8* rgb = stbi_load_from_memory(jpg.data(), int(jpg.size()), &w, &h, &comp, 3);
    if (!rgb) return false;
    toTile(rgb, w, h, p);
    stbi_image_free(rgb);
    p.shown = frame;
    return true;
}

// the picture's current frame in its y / u / v (loaded on first use); false: unreadable
bool current(Picture& p, int& frame) {
    if (p.failed) return false;
    if (!p.loaded) {
        p.loaded = true;
        if (!(p.movie ? loadMovie(p) : loadPng(p))) {
            p.failed = true;
            logf("missions", "mission grid: %s: %s can't be read; the host's picture shows", p.id.c_str(), p.path.c_str());
            return false;
        }
    }
    frame = 0;
    if (p.movie) {
        const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - s_start).count();
        frame = int(u64(t * double(p.fps)) % p.frames.size());
        if (frame != p.shown && !decodeFrame(p, frame)) {
            if (p.shown < 0) {
                p.failed = true;
                logf("missions", "mission grid: %s: preview.movie's frames don't decode; the host's picture shows", p.id.c_str());
                return false;
            }
            frame = p.shown;  // (a bad frame: the last good one stays)
        }
    }
    return true;
}

// a plane of the mosaic (I8: 8 x 4 texel blocks of 32 bytes, rows of blocks across the width): src (w x h) at x0, y0,
// its bottom row first (the panels' texture matrix flips V: 2026-12-12, the picture was upside down)
void putPlane(u32 plane, u32 planeW, u32 x0, u32 y0, const std::vector<u8>& src, u32 w, u32 h) {
    u8* base = g_base + plane;
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++) {
            const u32 X = x0 + x, Y = y0 + y;
            base[((Y >> 2) * (planeW >> 3) + (X >> 3)) * 32 + (Y & 3) * 8 + (X & 7)] = src[size_t(h - 1 - y) * w + x];
        }
}

// tile n of the mosaic shows picture pic at frame (column n % 4, row 3 - n / 4 from the top, as the game's slots)
void putTile(int n, const Picture& p) {
    const u32 tx = u32(n) % 4, ty = 3 - u32(n) / 4;
    putPlane(kPlaneY, kW, tx * kTileW, ty * kTileH, p.y, kTileW, kTileH);
    putPlane(kPlaneU, kW / 2, tx * kTileW / 2, ty * kTileH / 2, p.u, kTileW / 2, kTileH / 2);
    putPlane(kPlaneV, kW / 2, tx * kTileW / 2, ty * kTileH / 2, p.v, kTileW / 2, kTileH / 2);
}

int tileOf(u32 panel) {
    for (size_t i = 0; i < s_tiles.size(); i++)
        if (s_tiles[i].panel == panel) return int(i);
    for (size_t i = 0; i < s_tiles.size(); i++)
        if (!s_tiles[i].panel) {
            s_tiles[i] = Tile{panel, -1, -1};
            return int(i);
        }
    return -1;
}

}  // namespace

void reset() {
    s_pics.clear();
    s_tiles = {};
    // the whole mosaic black (Y 0, U / V 128): a panel's picture rolls up and down past its tile's edges, and the
    // zeros around it (Y / U / V all 0) showed as a bright green band (2026-12-12)
    std::memset(g_base + kPlaneY, 0, kW * kH);
    std::memset(g_base + kPlaneU, 128, kW * kH / 2);
    s_start = std::chrono::steady_clock::now();
}

int slotFor(const std::string& levelId, const std::string& thumbnailPng, int fallback) {
    if (thumbnailPng.empty() || s_pics.size() >= kMaxPictures) return -1;
    std::error_code ec;
    const fs::path png = pathOf(thumbnailPng), movie = png.parent_path() / "preview.movie";
    Picture p;
    p.id = levelId, p.fallback = fallback;
    if (fs::is_regular_file(movie, ec)) {
        const std::u8string u = movie.u8string();
        p.path.assign(u.begin(), u.end()), p.movie = true;
    } else if (fs::is_regular_file(png, ec)) p.path = thumbnailPng;
    else return -1;
    s_pics.push_back(std::move(p));
    return int(kSlotFirst + s_pics.size() - 1);
}

}  // namespace rt::previews

namespace rt {
using namespace previews;

// OBJProjection::Draw 7FD853A8 (panel r3, pass r4): a panel showing one of our slots draws a tile of our mosaic,
// the movie player's plane pointers swapped for the call (and its texture objects made again before and after)
void hle_OBJProjectionDraw(Ctx& c) {
    const u32 panel = c.r[3], slot = rd32(panel + kPanelSlot);
    if (c.r[4] != 2 || slot < kSlotFirst || slot - kSlotFirst >= s_pics.size()) {
        gfn::OBJProjectionDraw_orig(c);
        return;
    }
    Picture& p = s_pics[slot - kSlotFirst];
    const u32 player = rd32(kPlayerPtr);
    int frame = 0;
    const int tile = tileOf(panel);
    if (!guestPtr(player) || tile < 0 || !current(p, frame)) {
        wr32(panel + kPanelSlot, u32(p.fallback));
        gfn::OBJProjectionDraw_orig(c);
        wr32(panel + kPanelSlot, slot);
        return;
    }
    Tile& t = s_tiles[size_t(tile)];
    if (t.pic != int(slot - kSlotFirst) || t.frame != frame) putTile(tile, p), t.pic = int(slot - kSlotFirst), t.frame = frame;
    const u32 planes = player + kPlanes + 12 * rd8(player + kBuffer);
    const u32 saved[3] = {rd32(planes), rd32(planes + 4), rd32(planes + 8)};
    wr32(planes, kPlaneY), wr32(planes + 4, kPlaneU), wr32(planes + 8, kPlaneV);
    wr8(player + kTexObjsFor, 0xFF);
    wr32(panel + kPanelSlot, u32(tile));
    gfn::OBJProjectionDraw_orig(c);
    wr32(panel + kPanelSlot, slot);
    wr32(planes, saved[0]), wr32(planes + 4, saved[1]), wr32(planes + 8, saved[2]);
    wr8(player + kTexObjsFor, 0xFF);
}

}  // namespace rt
