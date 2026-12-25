// level.thumbnail(): a custom level's thumbnail.png from the game's own picture (level_thumb.h).
//
// The game builds each frame's picture in the XFB from display copies of the EFB: in a mission two halves (640 x 226
// each, rendered in EFB passes of their own), so one look at the EFB holds only part of the picture. Each display
// copy of the frame is captured right before it is made (Aurora's AuroraReadbackCaptureColor: the EFB at full
// resolution, RGBA8), each on a readback stream of its own (a stream keeps only its newest capture), and the parts
// are put back together where the copies land in the XFB. Red Two never calls VIConfigure, so Aurora's logical frame
// buffer is its default 640 x 480 and the EFB's pixels are that times one scale per axis (Aurora's own mapping:
// gx.cpp map_logical_scissor, GXFrameBuffer.cpp copy_disp). Red Two's GUI (ImGui) is drawn after the game's frame,
// so none of it is in the picture.
#include "level_thumb.h"

#include "runtime.h"

#include <aurora/gfx.hpp>
#include <dolphin/gx/GXAurora.h>
#include <png.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <vector>

namespace rt::thumb {
namespace {
namespace fs = std::filesystem;

constexpr float kLogicalW = 640.f, kLogicalH = 480.f;
constexpr int kMaxParts = 4;                      // display copies in one frame (the game makes 2)
constexpr int kWaitFrames = 240;                  // game frames to wait (for a frame, then for the GPU) before giving up

struct Part {
    u64 key = 0;
    unsigned sx = 0, sy = 0, w = 0, h = 0, line = 0;  // the copy (logical units)
    u32 pw = 0, ph = 0;                               // the EFB in pixels
    std::vector<u8> px;                               // RGBA, once back from the GPU
    bool back = false;
};
enum class State { Idle, Wanted, Capturing, Waiting };

std::mutex s_mu;
State s_state = State::Idle;
std::string s_path;
std::string s_owner;                     // who asked (poll hands the result to that one only)
unsigned s_outW = 640, s_outH = 360;     // the PNG (default 16:9)
bool s_keep = false;                     // requestPixels: the picture goes to Result rgba, no file, no log
std::vector<Part> s_parts;
unsigned s_lines = 0;  // the XFB's height (logical lines)
int s_waited = 0;
u64 s_nextKey = 1;
AuroraReadbackStream s_streams[kMaxParts] = {};
bool s_haveResult = false;
Result s_result;

fs::path pathOf(const std::string& u) { return fs::path(std::u8string(u.begin(), u.end())); }

void finishLocked(bool ok, const std::string& why) {
    s_result = Result{ok, s_path, why};
    s_haveResult = true;
    s_state = State::Idle;
    s_parts.clear();
    if (s_keep) return;
    if (ok) logf("thumb", "picture saved: %s", s_path.c_str());
    else logf("thumb", "no picture: %s", why.c_str());
}

// The parts put together, the middle of it at the PNG's shape shrunk to its size: each output pixel is the average of
// the picture's pixels under it. RGBA.
bool compose(std::vector<u8>& out) {
    const Part& p0 = s_parts.front();
    const float scaleX = float(p0.pw) / kLogicalW, scaleY = float(p0.ph) / kLogicalH;
    const float left = float(p0.sx) * scaleX, fullW = float(p0.w) * scaleX, fullH = float(s_lines) * scaleY;
    if (fullW < 16.f || fullH < 16.f) return false;
    const float aspect = float(s_outW) / float(s_outH);
    float cw = fullW, ch = fullW / aspect, cx = 0.f, cy = 0.f;
    if (ch > fullH) ch = fullH, cw = fullH * aspect, cx = (fullW - cw) * 0.5f;
    else cy = (fullH - ch) * 0.5f;
    // the part that holds picture row y (pixels) and that row in its EFB; null: none (a gap stays black)
    auto rowOf = [&](int y, int& srcRow) -> const Part* {
        for (const Part& p : s_parts) {
            const int top = int(float(p.line) * scaleY + 0.5f), rows = int(float(p.h) * scaleY + 0.5f);
            if (y < top || y >= top + rows) continue;
            srcRow = int(float(p.sy) * scaleY + 0.5f) + (y - top);
            return srcRow >= 0 && srcRow < int(p.ph) ? &p : nullptr;
        }
        return nullptr;
    };
    out.assign(size_t(s_outW) * s_outH * 4, 0);
    const float fx = cw / float(s_outW), fy = ch / float(s_outH);
    for (unsigned oy = 0; oy < s_outH; oy++) {
        const int ya = int(cy + float(oy) * fy), yb = std::max(ya + 1, int(cy + float(oy + 1) * fy));
        for (unsigned ox = 0; ox < s_outW; ox++) {
            const int xa = int(left + cx + float(ox) * fx), xb = std::max(xa + 1, int(left + cx + float(ox + 1) * fx));
            u32 r = 0, g = 0, b = 0, n = 0;
            for (int y = ya; y < yb; y++) {
                int sr = 0;
                const Part* p = rowOf(y, sr);
                if (!p) continue;
                const u8* src = p->px.data() + size_t(sr) * p->pw * 4;
                for (int x = std::max(xa, 0); x < std::min(xb, int(p->pw)); x++) r += src[x * 4], g += src[x * 4 + 1], b += src[x * 4 + 2], n++;
            }
            u8* o = out.data() + (size_t(oy) * s_outW + ox) * 4;
            if (n) o[0] = u8(r / n), o[1] = u8(g / n), o[2] = u8(b / n);
            o[3] = 255;
        }
    }
    return true;
}

// the PNG, written beside the old one and then put in its place (the menus never read half a file). "" or why not.
std::string writePng(const std::vector<u8>& rgba) {
    png_image img{};
    img.version = PNG_IMAGE_VERSION;
    img.width = s_outW;
    img.height = s_outH;
    img.format = PNG_FORMAT_RGBA;
    png_alloc_size_t size = 0;
    if (!png_image_write_to_memory(&img, nullptr, &size, 0, rgba.data(), 0, nullptr) || !size) {
        png_image_free(&img);
        return "the PNG could not be made";
    }
    std::vector<u8> buf(size);
    if (!png_image_write_to_memory(&img, buf.data(), &size, 0, rgba.data(), 0, nullptr)) {
        png_image_free(&img);
        return "the PNG could not be made";
    }
    png_image_free(&img);
    const fs::path file = pathOf(s_path), tmp = pathOf(s_path + ".saving");
    {
        std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
        if (!o) return "the PNG can't be written (is the folder read-only?)";
        o.write(reinterpret_cast<const char*>(buf.data()), std::streamsize(size));
        if (!o) return "the PNG could not be written fully";
    }
    std::error_code ec;
    fs::rename(tmp, file, ec);
    if (ec) {
        fs::remove(tmp, ec);
        return "the PNG could not be put in place";
    }
    return "";
}

}  // namespace

std::string request(const std::string& pngPath, const std::string& owner, unsigned width, unsigned height) {
    std::lock_guard lk(s_mu);
    if (s_state != State::Idle || s_haveResult) return "a picture is being taken";
    if (pngPath.empty()) return "no file to write it to";
    if (width < 16 || height < 16 || width > 1920 || height > 1080) return "the picture's size is 16 x 16 to 1920 x 1080";
    s_path = pngPath;
    s_keep = false;
    s_owner = owner;
    s_outW = width, s_outH = height;
    s_state = State::Wanted;
    s_waited = 0;
    s_parts.clear();
    s_haveResult = false;
    logf("thumb", "picture asked for: %s", pngPath.c_str());
    return "";
}

std::string requestPixels(const std::string& owner, unsigned width, unsigned height) {
    std::lock_guard lk(s_mu);
    if (s_state != State::Idle || s_haveResult) return "a picture is being taken";
    if (width < 16 || height < 16 || width > 1920 || height > 1080) return "the picture's size is 16 x 16 to 1920 x 1080";
    s_path.clear();
    s_keep = true;
    s_owner = owner;
    s_outW = width, s_outH = height;
    s_state = State::Wanted;
    s_waited = 0;
    s_parts.clear();
    return "";
}

bool busy() {
    std::lock_guard lk(s_mu);
    return s_state != State::Idle;
}

void displayCopy(unsigned srcX, unsigned srcY, unsigned width, unsigned height, unsigned line, unsigned lines, bool completes) {
    std::lock_guard lk(s_mu);
    if (s_state == State::Wanted) {
        if (line != 0) return;  // (the frame's first copy starts it)
        s_state = State::Capturing;
        s_parts.clear();
        s_lines = lines;
    }
    if (s_state != State::Capturing) return;
    if (aurora::gfx::is_offscreen()) return;  // (not the game's picture)
    if (int(s_parts.size()) >= kMaxParts || lines != s_lines) return finishLocked(false, "the frame was not made the usual way");
    const size_t i = s_parts.size();
    if (!s_streams[i]) s_streams[i] = AuroraReadbackCreateStream();
    Part p;
    p.key = s_nextKey++;
    p.sx = srcX, p.sy = srcY, p.w = width, p.h = height, p.line = line;
    if (!AuroraReadbackCaptureColor(s_streams[i], p.key, &p.pw, &p.ph) || !p.pw || !p.ph)
        return finishLocked(false, "the renderer could not read the frame");
    s_parts.push_back(std::move(p));
    if (completes) s_state = State::Waiting, s_waited = 0;
}

bool poll(Result& out, const std::string& owner) {
    std::lock_guard lk(s_mu);
    if (owner != s_owner) return false;  // (another owner's picture: its own poll moves it on and collects it)
    if (s_state == State::Wanted || s_state == State::Capturing) {
        if (++s_waited > kWaitFrames) finishLocked(false, "no frame was drawn to take it from");
    } else if (s_state == State::Waiting) {
        bool all = true;
        for (size_t i = 0; i < s_parts.size(); i++) {
            Part& p = s_parts[i];
            if (p.back) continue;
            p.px.resize(size_t(p.pw) * p.ph * 4);
            AuroraReadbackDest d{p.key, p.px.data(), u32(p.px.size()), GX_FALSE};
            if (AuroraReadbackGet(s_streams[i], &d, 1) && d.found) p.back = true;
            else all = false;
        }
        if (all) {
            std::vector<u8> rgba;
            if (!compose(rgba)) finishLocked(false, "the frame was too small");
            else if (s_keep) {
                finishLocked(true, "");
                s_result.rgba = std::move(rgba), s_result.width = s_outW, s_result.height = s_outH;
            } else if (const std::string why = writePng(rgba); !why.empty()) finishLocked(false, why);
            else finishLocked(true, "");
        } else if (++s_waited > kWaitFrames) {
            finishLocked(false, "the picture never came back from the graphics card");
        }
    }
    if (!s_haveResult) return false;
    out = s_result;
    s_haveResult = false;
    return true;
}

}  // namespace rt::thumb
