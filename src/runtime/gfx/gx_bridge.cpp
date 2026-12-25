// Renders the game's GX command stream with Aurora.
//
// Aurora decodes raw BP/CP/XF registers and draws itself, but it takes memory references
// (vertex arrays, textures, palettes, EFB copy destinations) as host pointers through its own
// GX_AURORA sub-commands, as a source port's GX calls would send them. The game's stream has
// the hardware form instead: physical addresses in CP 0xA0-0xAF, BP TX_SETIMAGE3, the TLUT
// load registers and the copy registers. This bridge forwards the stream and translates those:
//   * vertex arrays: sized from the indices the draws actually use (Aurora uploads whole arrays)
//   * textures: one LOAD_TEXOBJ per changed texture map before a draw, from the raw registers
//     (Aurora caches textures by content hash, so memory the game rewrites shows up)
//   * palettes: TMEM TLUT loads are remembered and bound to Aurora TLUT slots at draw time
//   * EFB copies: source rect, destination size/format/address; display copies end the frame
// Display lists are inlined by the CP model (hw/gx_fifo.cpp), so CALL_DL never arrives here.
#include "gx_bridge.h"
#include "bloom.h"
#include "warp.h"
#include "hyperspace.h"
#include "wireframe.h"
#include "scorch_draw.h"

#include <aurora/aurora.h>
#include <aurora/event.h>
#include <aurora/gfx.h>
#include <aurora/gfx.hpp>
#include <dolphin/gx/GXStruct.h>
#include <aurora/texture.hpp>
#include <SDL3/SDL_filesystem.h>
#include <SDL3/SDL_hints.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_properties.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include <xxhash.h>
#include <dolphin/gx/GXAurora.h>
#include <dolphin/gx/GXCommandList.h>

#include <algorithm>
#include <atomic>
#include <array>
#include <bitset>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <initializer_list>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "../../../extern/aurora/lib/gx/fifo.hpp"
#include "../../../extern/aurora/lib/webgpu/gpu.hpp"  // (enable_normal_buffer, enable_glow_buffer: sceneTargetsEarly)

#ifdef _WIN32
// user32 SetWindowPos without pulling <windows.h> into this file (its macros clash with GX names).
extern "C" __declspec(dllimport) int __stdcall SetWindowPos(void*, void*, int, int, int, int, unsigned);
extern "C" __declspec(dllimport) long long __stdcall GetWindowLongPtrW(void*, int);
extern "C" __declspec(dllimport) long long __stdcall SetWindowLongPtrW(void*, int, long long);
extern "C" __declspec(dllimport) int __stdcall GetSystemMetrics(int);
extern "C" __declspec(dllimport) int __stdcall ShowWindow(void*, int);
#endif
#include "../achievements.h"
#include "../discord.h"
#include "../hw/gx_fifo.h"
#include "../hw/musyx_dsp.h"
#include "../hotkeys.h"
#include "../screenshot.h"
#include "../level_thumb.h"
#include "../mods.h"
#include "../ext.h"
#include "tex_dump.h"
#include "glow.h"
#include "../runtime.h"
#include "../savestate.h"
#include "../settings.h"
#include "../terrain.h"
#include "../lighting.h"
#include "../gfx_settings.h"
#include "fog_volume.h"

namespace rt::gfx {
namespace fifo = aurora::gx::fifo;

namespace {

bool s_enabled = false;
bool s_inFrame = false;
u64 s_lastFrameTb = 0;
u64 s_frames = 0;
u64 s_vblanks = 0;    // retraces seen (R2_GX_SKIP windows)
u32 s_frameDraws = 0;  // draws so far in this presented frame (R2_GX_SKIP i<from>-<to>)
ShadowCasters s_shadowCasters;  // this pass's solid models for the sun shadows (shadowCapture)
bool s_shadowHold = false;           // the pass's lighting marker went by: nothing more until the next pass
float s_bigCasterR = 0.f, s_bigCaster[3] = {};  // the largest caster draw of the last pass: radius, middle (lua.log)
float s_passBigR = 0.f, s_passBig[3] = {};
bool s_skyWindow = false;      // inside the game's sky draw (kSkyDrawMagic): no shadow casters
bool s_noShadowWindow = false;  // (kNoShadowMagic)
bool s_instanceWindow = false;  // (kInstanceMagic)
std::vector<float> s_instanceQueue[256];
u32 s_instanceNext = 0;
bool s_zWriteWindow = false;   // inside a custom level's trees (kDepthWriteMagic): depth written, alpha cut out
// a second view of the world (kSecondViewMagic): between its markers, drawn into a tool's offscreen pass
// (s_secondViewPass; none: its draws are dropped); its texture copies are dropped, no shadow casters, hull or lighting
bool s_secondView = false, s_secondViewPass = false;
u32 s_passSkyDraws = 0, s_skyDraws = 0;  // solid draws the sky window kept from the shadows (this pass, the last)
void shadowPassEnd();
bool s_topCopied = false;  // this frame already has a display copy at the XFB's first line

// --- raw state shadowed from the stream ---
u32 s_bpMask = 0xFFFFFF;
u32 s_bp[256] = {};
u32 s_vcdLo = 0, s_vcdHi = 0, s_vatA[8] = {}, s_vatB[8] = {}, s_vatC[8] = {};
u32 s_cpMtxA = 0;         // CP 0x30: position matrix index (draws without per-vertex indices)
float s_xfMtx[256] = {};  // XF 0x000-0x0FF: position/texture matrices (where sprites are, drawExtentX)
// Everything the stream set, for a save state: after a load it is replayed (bridgeAfterLoad)
std::bitset<256> s_bpValid;   // BP registers written so far
u32 s_cp[256] = {};           // CP registers as written
std::bitset<256> s_cpValid;
constexpr u32 kXfShadow = 0x1058;  // XF memory (matrices, lights) and registers
u32 s_xfMem[kXfShadow] = {};
u16 s_xfBlock[kXfShadow] = {};     // XF loads by start address: their length (Aurora takes blocks)

struct Array {
    u32 base = 0;       // physical
    u32 stride = 0;
    u32 sentSize = 0;   // size Aurora has; 0 = not sent since the base changed
};
Array s_arrays[16];

struct TexMap {
    bool dirty = true;
    u64 frame = ~0ull;  // frame the map was last sent
    u32 tlutSlot = ~0u, tlutId = 0;  // a palette texture's Aurora palette slot and its object, as sent
    glow::Bind glowSent{~0u};  // the glow mask last sent for it (gfx/glow.cpp; ~0: send again)
};
TexMap s_tex[8];

struct TlutLoad {
    u32 addr = 0, entries = 0;
    // The palette's contents, hashed once after the load (bindTlut). The hardware copies a palette
    // into TMEM when it is loaded: draws until the next load use that copy, so neither does memory
    // changed since then count. Hashing at every draw cost the dock ~7 ms a frame on a Steam Deck
    // (~7,500 draws, each binding its palettes again).
    u64 hash = 0;
    bool hashed = false;
};
std::unordered_map<u32, TlutLoad> s_tlutLoads;  // TMEM offset -> last load
struct TlutSlot {
    u32 tmem = ~0u, fmt = 0, addr = 0, entries = 0, id = 0;
};
TlutSlot s_tlutSlots[16];
u32 s_tlutNext = 0;
std::unordered_map<u64, u32> s_tlutIds;  // content key -> Aurora TLUT object id
u32 s_nextTlutId = 1;

inline u32 be16(const u8* p) { return (u32(p[0]) << 8) | p[1]; }
inline u32 be32(const u8* p) { return (u32(p[0]) << 24) | (u32(p[1]) << 16) | (u32(p[2]) << 8) | p[3]; }

void aur(u16 sub) {
    fifo::write_u8(GX_AURORA);
    fifo::write_u16(sub);
}

// ---------------------------------------------------------------------------------------
// frames
// ---------------------------------------------------------------------------------------
u64 s_lastPollTb = 0;

void pollEvents() {
    s_lastPollTb = tbNow();
    const AuroraEvent* e = aurora_update();
    for (; e && e->type != AURORA_NONE; ++e) {
        if (e->type == AURORA_EXIT) {
            logf("gfx", "window closed");
            quitToDesktop();
        }
        if (e->type == AURORA_SDL_EVENT) {
            menuEvent(&e->sdl);
            touchEvent(&e->sdl);
            audio::deviceEvent(&e->sdl);
        }
        // F11 or Alt+Enter: toggle fullscreen
        if (e->type == AURORA_SDL_EVENT && e->sdl.type == SDL_EVENT_KEY_DOWN && !e->sdl.key.repeat &&
            (e->sdl.key.key == SDLK_F11 || (e->sdl.key.key == SDLK_RETURN && (e->sdl.key.mod & SDL_KMOD_ALT)))) {
            if (SDL_Window* w = aurora_get_window()) {
                const bool full = (SDL_GetWindowFlags(w) & SDL_WINDOW_FULLSCREEN) != 0;
                SDL_SetWindowFullscreen(w, !full);
                settings::get().fullscreen = !full;
                settings::get().fullscreenSession = false;  // (the player's own choice from now on)
                settings::save();
            }
        }
    }
}

// The lighting engine's normal target and the bloom's glow target change the scene's render target layout when they
// first turn on (Aurora: from the frame after the first resolve_pass asking for them, then for good), and Aurora then
// builds every cached pipeline again for the new layout (pipeline_cache.cpp begin_pipeline_frame ->
// rebuild_pipeline_cache) while draws whose pipeline is not built yet are skipped: the first custom level (the Mission
// Creator) stalled ~0.5 s and flickered for seconds, the second open was smooth. Turned on here, before the shader
// precompile, when their settings are on, so the boot builds the pipelines for the layout the levels use. One empty
// frame makes Aurora notice the new layout (its queue then holds the rebuild, which precompileShaders waits for).
void sceneTargetsEarly() {
    const bool normals = gfxsettings::lighting();
    const bool glow = gfxsettings::bloom() && gfxsettings::glowMasks();
    if (!normals && !glow) return;
    if ((!normals || aurora::webgpu::g_graphicsConfig.normalBuffer) && (!glow || aurora::webgpu::g_graphicsConfig.glowBuffer)) {
        logf("gfx", "scene targets on from the start: normals %s, glow %s", normals ? "on" : "off", glow ? "on" : "off");
        return;
    }
    aurora::gfx::synchronize();  // (the render worker idle while the targets change)
    const bool n = normals && aurora::webgpu::enable_normal_buffer();
    const bool g = glow && aurora::webgpu::enable_glow_buffer();
    pollEvents();
    if (aurora_begin_frame()) aurora_end_frame();
    logf("gfx", "scene targets turned on at boot: normals %s, glow %s (pipelines built for that layout now)",
         normals ? (n ? "on" : "refused (MSAA?)") : "off (lighting off)", glow ? (g ? "on" : "refused (MSAA?)") : "off (bloom off)");
}

// Every pipeline in the cache - each one the game has drawn with on this PC - is built before
// the game starts (the player's choice: nothing seen before pops in while its shader compiles;
// Aurora skips a draw until its pipeline exists). Aurora queues them all when it initializes
// (rebuild_pipeline_cache, in the order the game first used them); with Dawn's blob cache that
// takes ~2 s, after a graphics driver update each one compiles again (~25 ms on Aurora's one
// worker: ~55 s for 2,100; patch 0020's 8 workers: ~10 s). The texture packs' prefetch (mods.cpp,
// setting prefetch_textures) runs meanwhile and is waited for too. The setting
// precompile_shaders off (Display page) or R2_NO_PRECOMPILE=1 starts the game at once: the
// queue is still built, on the workers while the game runs, and a draw whose pipeline is not
// built yet is skipped (or drawn by the ubershader, if that is on) until it is.
void precompileShaders() {
    const AuroraStats* st = aurora_get_stats();
    if (!st) return;
    if (envFlag("R2_NO_PRECOMPILE") || !settings::get().precompileShaders) {
        logf("gfx", "shaders not precompiled (setting): %u from the cache compile while the game runs",
             st->createdPipelines + st->queuedPipelines);
        return;
    }
    const u64 t0 = tbNow();
    u32 total = 0;
    bool waited = false;
    for (;;) {
        const u32 queued = st->queuedPipelines;
        const auto tex = aurora::texture::prefetch_status();
        if (queued == 0 && tex.done >= tex.total) break;
        waited = true;
        const u32 done = st->createdPipelines;
        total = std::max(total, done + queued);
        diagUiFrame();  // (a freeze here is reported in the log like one in the game)
        pollEvents();
        if (aurora_begin_frame()) {
            drawShaderProgress(done, total, tex.done, tex.total, tex.bytes);
            aurora_end_frame();
        }
        SDL_Delay(16);
    }
    if (!waited) return;
    const auto tex = aurora::texture::prefetch_status();
    logf("gfx", "before the game started (%.1f s): %u pipelines built, %llu textures prefetched (%.1f GiB%s)",
         double(tbNow() - t0) / double(kTbClock), st->createdPipelines, (unsigned long long)tex.total,
         double(tex.bytes) / double(1ull << 30), tex.budgetFull ? ", memory budget reached" : "");
}

// The launcher: the settings menu (menu.cpp, in a launcher mode) before the game boots, so
// everything - display, texture packs, shader preparation, controls, achievements - can be set
// before anything of the game runs. On by default (settings::launcher, the first page's "Show
// launcher at start"); R2_LAUNCHER=1/0 overrides (a restart sets it: a reset goes straight into
// the game, "Back to launcher" here), then automated runs skip it, then --launcher /
// --no-launcher, then the setting. Aurora is up meanwhile: its workers build the cached
// pipelines and prefetch textures while the player looks at the settings.
namespace cacheguard { void frame(); }  // (a damaged GPU cache, below)

bool launcherWanted(int argc, char** argv) {
    if (const char* e = getenv("R2_LAUNCHER"); e && *e) return *e == '1';
    if (ext::bootShortcut()) return false;  // a tool's boot shortcut (--skipmenu): straight into the test level
    if (envFlag("R2_BACKGROUND") || envFlag("R2_HEADLESS") || getenv("R2_INPUT") || envFlag("R2_MENU")) return false;
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--launcher")) return true;
        if (!strcmp(argv[i], "--no-launcher") || !strcmp(argv[i], "--play")) return false;  // (--play: RecompLauncher's Play)
    }
    return settings::get().launcher;
}

void runLauncher() {
    logf("gfx", "launcher open");
    const u64 t0 = tbNow();
    discord::setLauncher(true);  // Rich Presence: "In the launcher"
    ext::launcherOpen();  // (a tool's boot shortcut stops: the launcher's buttons choose)
    launcherOpen();
    for (;;) {
        diagUiFrame();  // (a freeze here is reported in the log like one in the game)
        // test: R2_LAUNCHER_FREEZE_TEST=<s> freezes the launcher once, 12 s, that long after it opened
        if (static double freezeAt = getenv("R2_LAUNCHER_FREEZE_TEST") ? atof(getenv("R2_LAUNCHER_FREEZE_TEST")) : -1.0;
            freezeAt >= 0 && double(tbNow() - t0) / double(kTbClock) >= freezeAt) {
            freezeAt = -1.0;
            logf("gfx", "launcher freeze test: 12 s");
            SDL_Delay(12000);
        }
        pollEvents();  // (closing the window quits)
        ra::idle();    // a login from the ACHIEVEMENTS page
        bool start = false;
        if (aurora_begin_frame()) {
            start = launcherFrame();
            aurora_end_frame();
            cacheguard::frame();
        }
        if (start) break;
        SDL_Delay(8);
    }
    discord::setLauncher(false);
    logf("gfx", "launcher: game started after %.1f s; settings: %s", double(tbNow() - t0) / double(kTbClock),
         settings::summary().c_str());
}

void testQuad();
bool s_testClear = false;  // R2_GFX_TEST: clear each frame to magenta (is presentation working?)
bool s_xfb = true;         // R2_NO_XFB: present the EFB instead of the emulated XFB
bool s_copyLog = false;  // R2_COPY_LOG: every display copy and where it lands

// Aurora renders on its own thread (GX_PROCESSING_THREAD); gpSync waits until it has caught
// up with every command sent. The game sees the GPU's progress only through draw done, draw
// sync tokens and the CP's status and pointers: syncing there keeps memory the game reuses
// afterwards (vertex arrays, textures) from being read late. R2_GX_THREAD=0 renders inline.
bool s_gxThread = false;
// The game thread's waits on Aurora (R2_FRAME_LOG): syncs and the time they took, and the time
// beginning a frame took (Aurora waits there for a free frame slot)
u64 s_syncs = 0, s_syncTb = 0, s_beginTb = 0;
// The GX worker (after onCommand): the bridge's work for most commands on a thread of its own.
// workerDrain: the game thread waits until it has handled every command handed over so far.
void workerDrain();
u64 s_workerWaits = 0, s_workerWaitTb = 0;  // those waits (R2_FRAME_LOG)
void gpSync() {
    workerDrain();  // (the bridge first: commands it still holds have not reached Aurora)
    if (s_gxThread && s_inFrame) {
        const u64 t0 = tbNow();
        fifo::drain();
        s_syncs++;
        s_syncTb += tbNow() - t0;
    }
}

void ensureFrame() {
    if (s_inFrame) return;
    pollEvents();
    const u64 t0 = tbNow();
    s_inFrame = aurora_begin_frame();
    s_beginTb += tbNow() - t0;
    if (s_inFrame && s_testClear) {
        aur(GX_AURORA_CLEAR);
        fifo::write_u8(0x0F);  // whole target, color, alpha, depth
        for (int i = 0; i < 4; i++) fifo::write_u32(0);
        fifo::write_u8(255); fifo::write_u8(0); fifo::write_u8(255); fifo::write_u8(255);
        fifo::write_u32(0xFFFFFF);
        testQuad();
    }
}

// A green quad drawn purely with raw hardware registers, as the game's own GX code would.
void testQuad() {
    auto bp = [](u32 v) { fifo::write_u8(0x61); fifo::write_u32(v); };
    auto cp = [](u8 r, u32 v) { fifo::write_u8(0x08); fifo::write_u8(r); fifo::write_u32(v); };
    auto xf = [](u16 a, std::initializer_list<u32> vals) {
        fifo::write_u8(0x10);
        fifo::write_u32((u32(vals.size() - 1) << 16) | a);
        for (u32 v : vals) fifo::write_u32(v);
    };
    auto f = [](float x) { u32 u; memcpy(&u, &x, 4); return u; };
    cp(0x50, 0x2200);      // POS, CLR0 direct
    cp(0x60, 0);
    cp(0x70, 0x40016009);  // POS XYZ f32, CLR0 RGBA8
    xf(0x1008, {1});       // one color
    xf(0x1009, {1});
    xf(0x100E, {1});       // color0: vertex color, no lighting
    xf(0x1010, {1});
    xf(0x103F, {0});
    bp(0x00000010);        // genmode: 1 color, 0 texgens, 1 stage, no culling
    bp(0xC008FFFA);        // TEV color = RASC
    bp(0xC108FFD0);        // TEV alpha = RASA
    bp(0x2800003F);        // stage 0: no texture, color0
    bp(0x41000018);        // color+alpha update, no blending
    bp(0x40000000);        // no Z
    bp(0xF33F0000);        // alpha test always
    xf(0x0000, {f(1), 0, 0, 0, 0, f(1), 0, 0, 0, 0, f(1), 0});
    cp(0x30, 0);
    xf(0x1018, {0});
    xf(0x101A, {f(320), f(-240), f(16777215), f(660), f(580), f(16777215)});
    xf(0x1020, {f(2.f / 640), f(-1), f(-2.f / 480), f(1), 0, f(-0.5f), 1});
    bp(0x20154154);
    bp(0x213D3333);
    bp(0x590D5B56);  // scissor offset 340 in Aurora's (negated) convention
    fifo::write_u8(0x80);  // quads, format 0
    fifo::write_u16(4);
    const float vtx[4][2] = {{100, 100}, {540, 100}, {540, 380}, {100, 380}};
    for (auto& v : vtx) {
        fifo::write_u32(f(v[0]));
        fifo::write_u32(f(v[1]));
        fifo::write_u32(0);
        fifo::write_u32(0x00FF00FF);
    }
    fifo::finish_draw();
}

// R2_FRAME_LOG: every 10 s, presented frame intervals against the retrace period (how many
// overran it) and the time Aurora's end of frame (submit, present) took.
void frameLog(u64 endStart, u64 endDone) {
    // R2_FRAME_LOG=1: every 10 s; =<n> (2 or more): every n seconds
    static const int secs = getenv("R2_FRAME_LOG") ? std::max(1, atoi(getenv("R2_FRAME_LOG"))) : 0;
    if (!secs) return;
    static u64 last = 0, windowStart = 0, frames = 0, over = 0, maxInterval = 0, endSum = 0, endMax = 0, drawsSum = 0,
               drawsMax = 0;
    // Aurora's per-frame buffers, largest frame (its stats describe the last frame it finished)
    static u32 vertMax = 0, idxMax = 0, uniMax = 0, storMax = 0;
    const u64 period = u64(double(kTbClock) / viRate());
    if (last) {
        const u64 interval = endDone - last;
        if (interval > period + period / 2) over++;
        maxInterval = std::max(maxInterval, interval);
    }
    last = endDone;
    if (!windowStart) windowStart = endDone;
    frames++;
    endSum += endDone - endStart;
    endMax = std::max(endMax, endDone - endStart);
    drawsSum += s_frameDraws;
    drawsMax = std::max<u64>(drawsMax, s_frameDraws);
    if (const AuroraStats* st = aurora_get_stats()) {
        vertMax = std::max(vertMax, st->lastVertSize);
        idxMax = std::max(idxMax, st->lastIndexSize);
        uniMax = std::max(uniMax, st->lastUniformSize);
        storMax = std::max(storMax, st->lastStorageSize);
    }
    if (endDone - windowStart >= u64(secs == 1 ? 10 : secs) * kTbClock) {
        auto ms = [](u64 tb) { return double(tb) * 1000.0 / double(kTbClock); };
        logf("frame", "%llu frames (%.1f fps), %llu over 1.5 periods, longest %.2f ms; end of frame avg %.2f max %.2f ms; "
             "%llu draws/frame (max %llu); largest frame: verts %u KiB, indices %u KiB, uniforms %u KiB, storage %u KiB; "
             "waits on Aurora a frame: %.1f syncs %.2f ms, frame start %.2f ms; on the GX worker: %.1f waits %.2f ms",
             (unsigned long long)frames, double(frames) * double(kTbClock) / double(endDone - windowStart),
             (unsigned long long)over, ms(maxInterval), ms(endSum) / double(frames), ms(endMax),
             (unsigned long long)(drawsSum / frames), (unsigned long long)drawsMax, vertMax >> 10, idxMax >> 10,
             uniMax >> 10, storMax >> 10, double(s_syncs) / double(frames), ms(s_syncTb) / double(frames),
             ms(s_beginTb) / double(frames), double(s_workerWaits) / double(frames), ms(s_workerWaitTb) / double(frames));
        windowStart = endDone;
        s_syncs = s_syncTb = s_beginTb = s_workerWaits = s_workerWaitTb = 0;
        frames = over = maxInterval = endSum = endMax = drawsSum = drawsMax = 0;
        vertMax = idxMax = uniMax = storMax = 0;
    }
}

void tileFrameEnd();

// A damaged GPU cache (dawn_cache.db / pipeline_cache.db: a start killed while Dawn wrote it) crashed every start
// inside aurora_initialize, before anything could be shown (2026-12-13, BUGS-AND-FIXES 2.44). A marker file is
// left in the cache folder while the GPU starts and taken away once frames are shown: a start that finds it there
// follows one that died starting. A damaged cache kills every start, a start ended from outside (a test stopped
// during the shader precompile, the window closed) only that one, and setting the cache aside costs a full shader
// build (4.y2): the marker counts the starts that died, and the second one in a row sends the cache files to
// cache_broken_<time>, to be built again.
namespace cacheguard {
std::filesystem::path s_marker;
constexpr int kFramesToTrust = 60;
const char* const kFiles[] = {"dawn_cache.db", "dawn_cache.db-shm", "dawn_cache.db-wal", "pipeline_cache.db",
                              "pipeline_cache.db-shm", "pipeline_cache.db-wal"};

void begin(const std::filesystem::path& dir) {
    namespace fs = std::filesystem;
    std::error_code ec;
    s_marker = dir / "gpu_starting";
    int died = 0;  // starts in a row that ended before frames were shown, this one's last start included
    if (fs::exists(s_marker, ec)) {
        std::ifstream in(s_marker);
        std::string line;
        while (std::getline(in, line))
            if (line.rfind("died=", 0) == 0) died = std::atoi(line.c_str() + 5);
        died++;
    }
    if (died == 1) {
        logf("gfx", "the last start ended while the GPU was starting (ended from outside, or a crash): cache kept; if this "
                    "start dies too, the cache is set aside");
    } else if (died >= 2) {
        char stamp[32];
        const std::time_t now = std::time(nullptr);
        std::strftime(stamp, sizeof stamp, "%Y-%m-%d_%H-%M-%S", std::localtime(&now));
        const fs::path aside = dir / (std::string("cache_broken_") + stamp);
        int moved = 0;
        for (const char* f : kFiles) {
            if (!fs::exists(dir / f, ec)) continue;
            fs::create_directories(aside, ec);
            fs::rename(dir / f, aside / f, ec);
            if (ec) fs::remove(dir / f, ec);  // (could not move it: gone, so it is built again)
            moved++;
        }
        logf("gfx", "%d starts in a row ended while the GPU was starting: %d cache file(s) set aside in %s, built again now",
             died, moved, aside.string().c_str());
        died = 0;
    }
    std::ofstream(s_marker) << "Red Two is starting the GPU (taken away once frames are shown)\ndied=" << died << "\n";
}

void frame() {
    static int frames = 0;
    if (++frames != kFramesToTrust || s_marker.empty()) return;
    std::error_code ec;
    std::filesystem::remove(s_marker, ec);
}
}  // namespace cacheguard

void residentFrameEnd();  // (below)
void endFrame() {
    if (!s_inFrame) return;
    menuDraw();
    touchDraw();
    cleanViewFrame();
    residentFrameEnd();
    const u64 endStart = tbNow();
    mods::textureFrame(false);  // (Aurora's replacement counters reset at the end of a frame)
    aurora_end_frame();
    cacheguard::frame();
    mods::textureFrame(true);
    const u64 endDone = tbNow();
    frameLog(endStart, endDone);
    diagFramePresented(s_frameDraws, endDone - endStart);  // session log: perf lines, stall reports (profiler.cpp)
    // test: R2_VSYNC_TOGGLE_TEST=<s> flips V-Sync once that many seconds in, as the menu does
    static const u64 firstFrameTb = endDone;
    if (static double flipAt = getenv("R2_VSYNC_TOGGLE_TEST") ? atof(getenv("R2_VSYNC_TOGGLE_TEST")) : -1.0;
        flipAt >= 0 && double(endDone - firstFrameTb) / double(kTbClock) >= flipAt) {
        flipAt = -1.0;
        settings::get().vsync = !settings::get().vsync;
        logf("gfx", "V-Sync toggle test: %s", settings::get().vsync ? "on" : "off");
        applyDisplaySettings();
    }
    tileFrameEnd();
    shadowPassEnd();
    s_inFrame = false;
    s_frames++;
    s_frameDraws = 0;
    s_topCopied = false;
    s_lastFrameTb = tbNow();
}

// ---------------------------------------------------------------------------------------
// vertex arrays
// ---------------------------------------------------------------------------------------
u64 s_arraySends = 0, s_arrayBytes = 0;  // statistics (stats())

void sendArray(u32 n, u32 need) {
    Array& a = s_arrays[n];
    if (!a.base) return;
    if (a.sentSize && need <= a.sentSize) return;
    u32 size = a.sentSize ? a.sentSize : 256;
    while (size < need) size *= 2;
    const u32 phys = a.base & 0x3FFFFFFF;
    if (phys >= kMem1Mapped) return;
    if (size > kMem1Mapped - phys) size = kMem1Mapped - phys;
    u8* host = physPtr(a.base, size);
    if (!host) return;
    aur(u16(GX_AURORA_LOAD_ARRAYBASE | n));
    fifo::write_u64(reinterpret_cast<u64>(host));
    fifo::write_u32(size);
    fifo::write_u8(0);  // big-endian data
    a.sentSize = size;
    s_arraySends++;
    s_arrayBytes += size;
}

u32 compSize(u32 fmt) { return fmt <= 1 ? 1 : fmt <= 3 ? 2 : fmt == 4 ? 4 : 0; }
u32 colSize(u32 fmt) {
    static const u32 k[8] = {2, 3, 4, 2, 3, 4, 0, 0};
    return k[fmt & 7];
}

// Walk the vertices of a draw: grow each indexed array to cover the largest index used.
void prepareArrays(const u8* p) {
    const u32 fmt = p[0] & 7;
    const u32 count = be16(p + 1);
    const u32 lo = s_vcdLo, hi = s_vcdHi, A = s_vatA[fmt], B = s_vatB[fmt], C = s_vatC[fmt];
    struct Ref {
        u32 array, offset, bytes, count;  // count: indices per vertex for this attribute
    } refs[12];
    u32 nrefs = 0, off = 0;
    for (int i = 0; i < 9; i++)
        if (lo & (1u << i)) off += 1;
    auto attr = [&](u32 type, u32 array, u32 directBytes, u32 idxPerVtx) {
        if (type == 1) off += directBytes;
        else if (type >= 2) {
            const u32 b = type == 2 ? 1 : 2;
            refs[nrefs++] = {array, off, b, idxPerVtx};
            off += b * idxPerVtx;
        }
    };
    attr((lo >> 9) & 3, 0, compSize((A >> 1) & 7) * ((A & 1) ? 3 : 2), 1);
    const bool nbt = (A >> 9) & 1;
    attr((lo >> 11) & 3, 1, compSize((A >> 10) & 7) * (nbt ? 9 : 3), (nbt && (A >> 31)) ? 3 : 1);
    attr((lo >> 13) & 3, 2, colSize((A >> 14) & 7), 1);
    attr((lo >> 15) & 3, 3, colSize((A >> 18) & 7), 1);
    const u32 texCnt[8] = {(A >> 21) & 1, B & 1, (B >> 9) & 1, (B >> 18) & 1, (B >> 27) & 1, (C >> 5) & 1, (C >> 14) & 1, (C >> 23) & 1};
    const u32 texFmt[8] = {(A >> 22) & 7, (B >> 1) & 7, (B >> 10) & 7, (B >> 19) & 7, (B >> 28) & 7, (C >> 6) & 7, (C >> 15) & 7, (C >> 24) & 7};
    for (u32 t = 0; t < 8; t++) attr((hi >> (2 * t)) & 3, 4 + t, compSize(texFmt[t]) * (texCnt[t] ? 2 : 1), 1);
    // 8-bit indices (the common case) cannot pass 255: size those arrays for 256 entries at
    // once instead of scanning every draw's indices. 16-bit ones are scanned unless the array
    // already went up big enough for any index.
    u32 n = 0;
    for (u32 r = 0; r < nrefs; r++) {
        const Array& a = s_arrays[refs[r].array];
        const u32 stride = a.stride ? a.stride : 16;
        if (a.sentSize && a.sentSize >= (refs[r].bytes == 1 ? 256u : 65536u) * stride + 16) continue;
        refs[n++] = refs[r];
    }
    nrefs = n;
    if (!nrefs) return;
    // one tight loop per index (attribute outer, vertices inner: no per-vertex branching)
    const u32 vsize = off;
    for (u32 r = 0; r < nrefs; r++) {
        u32 maxIdx = 0;
        for (u32 k = 0; k < refs[r].count; k++) {
            const u8* q = p + 3 + refs[r].offset + k * refs[r].bytes;
            if (refs[r].bytes == 1) {
                for (u32 i = 0; i < count; i++, q += vsize) maxIdx = std::max<u32>(maxIdx, q[0]);
            } else {
                for (u32 i = 0; i < count; i++, q += vsize) maxIdx = std::max<u32>(maxIdx, u32(q[0]) << 8 | q[1]);
            }
        }
        const Array& a = s_arrays[refs[r].array];
        const u32 stride = a.stride ? a.stride : 16;
        sendArray(refs[r].array, (maxIdx + 1) * stride + 16);
    }
}

// ---------------------------------------------------------------------------------------
// textures and palettes
// ---------------------------------------------------------------------------------------
u32 texRegBase(u32 map) { return map < 4 ? 0x80 + map : 0xA0 + (map - 4); }
bool isPalette(u32 fmt) { return fmt == 8 || fmt == 9 || fmt == 10; }

// Bind the palette the texture names (TX_SETTLUT: TMEM offset + format) to an Aurora slot.
u32 bindTlut(u32 tlutReg) {
    const u32 tmem = tlutReg & 0x3FF, fmt = (tlutReg >> 10) & 3;
    auto it = s_tlutLoads.find(tmem);
    if (it == s_tlutLoads.end()) return 0;
    TlutLoad& ld = it->second;
    const u32 bytes = ld.entries * 2;
    const u8* src = physPtr(ld.addr, bytes);
    if (!src) return 0;
    if (!ld.hashed) {  // (once a load; see TlutLoad)
        ld.hash = XXH3_64bits(src, bytes);
        ld.hashed = true;
    }
    const u64 key = ld.hash ^ (u64(fmt) << 60) ^ (u64(ld.entries) << 40);
    u32& id = s_tlutIds[key];
    if (!id) id = s_nextTlutId++;
    u32 slot = 0;
    for (; slot < 16; slot++)
        if (s_tlutSlots[slot].tmem == tmem && s_tlutSlots[slot].fmt == fmt) break;
    if (slot == 16) slot = (s_tlutNext++) % 16;
    TlutSlot& s = s_tlutSlots[slot];
    if (s.tmem != tmem || s.fmt != fmt || s.id != id || s.addr != ld.addr || s.entries != ld.entries) {
        s = {tmem, fmt, ld.addr, ld.entries, id};
        aur(GX_AURORA_LOAD_TLUT);
        fifo::write_u8(u8(slot));
        fifo::write_u64(reinterpret_cast<u64>(src));
        fifo::write_u32(fmt);
        fifo::write_u16(u16(ld.entries));
        fifo::write_u32(id);
        fifo::write_u32(0);
    }
    return slot;
}

// Texture identity for Aurora's cache: one object id per (address, size, format, mips), and a
// version that changes when the texture's bytes do (hashed at most once per frame).
struct TexInfo {
    u32 id = 0, version = 0;
    u64 hash = 0, frame = ~0ull;
    u64 hashTb = 0;  // when the contents were last hashed
};
std::unordered_map<u64, TexInfo> s_texInfo;
u32 s_nextTexId = 1;
// bits a texel takes in memory: texture formats (GX_TF_*) and EFB copy formats (copyFormat)
u32 texelBits(u32 fmt) {
    switch (fmt) {
    case 0x00: case 0x08: case 0x0E: case 0x20: case 0x30: return 4;  // I4 C4 CMPR, R4 Z4
    case 0x01: case 0x02: case 0x09: case 0x11: case 0x22: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x39:
    case 0x3A: return 8;  // I8 IA4 C8, Z8 RA4 A8 R8 G8 B8 Z8M Z8L
    case 0x06: case 0x16: case 0x26: return 32;  // RGBA8, Z24X8 YUVA8
    default: return 16;
    }
}

// EFB copy destinations. Their contents live on the GPU (Aurora's copy textures, keyed by the
// destination's host pointer), not in guest memory, and Aurora samples the copy for any texture
// at that address - also after the game put other textures there: the Millennium Falcon's
// cockpit (The Asteroid Field) drew scraps of a rendered frame, or nothing, after the space slug
// cinematic. What the memory held at the copy is hashed; a texture read from there once it
// changed, with another size or texel depth than the copy, is what the game loaded there: the
// copy is dropped and the address is an ordinary texture again (Dolphin's texture cache drops
// its EFB copies the same way). Memory changes alone are not enough: guest memory does not
// hold what the hardware's copies would have written there (display copies never reach it),
// and leaving SELECT GAME the game draws a 640x452 texture at the second XFB's address, where
// it made a 640x450 copy at boot before filling memory with junk (that junk showed, full
// screen). Display copy destinations therefore always keep their copy.
struct CopyDest {
    u32 bytes = 0;         // the largest copy made there, in memory
    u32 w = 0, h = 0, bits = 0;  // the last copy: texels and bits a texel
    u64 hash = 0;          // of those bytes in guest memory, at the last copy
    u64 checked = ~0ull;   // frame of the last comparison
};
std::unordered_map<u32, CopyDest> s_copyDests;
std::unordered_set<u32> s_dispDests;  // display copy (XFB) destinations: their memory says nothing

u32 textureBytes(u32 fmt, u32 w, u32 h, u32 levels) {
    u32 bw = 4, bh = 4, bytes = 32;
    switch (fmt) {
    case 0: case 8: case 14: bw = 8; bh = 8; break;  // I4 C4 CMPR
    case 1: case 2: case 9: bw = 8; bh = 4; break;   // I8 IA4 C8
    case 6: bytes = 64; break;                        // RGBA8
    default: break;                                   // 4x4 blocks of 32 bytes
    }
    u32 total = 0;
    for (u32 l = 0; l < levels; l++) {
        total += ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bytes;
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
    }
    return total;
}

void textureIdentity(u32 addr, u32 image0, bool mips, u32 levels, const u8* host, u32& id, u32& version) {
    id = version = 0;
    if (s_copyDests.count(addr)) return;  // render target: let Aurora resolve it every time
    const u32 fmt = (image0 >> 20) & 0xF, w = (image0 & 0x3FF) + 1, h = ((image0 >> 10) & 0x3FF) + 1;
    const u32 bytes = textureBytes(fmt, w, h, levels);
    if (!physPtr(addr, bytes)) return;
    const u64 key = (u64(addr) << 32) ^ (u64(image0) << 1) ^ (mips ? 1 : 0) ^ (u64(levels) << 56);
    TexInfo& t = s_texInfo[key];
    if (!t.id) t.id = s_nextTexId++;
    // Rehashed once a frame, but no more than 60 times a second: at 144 fps hashing every frame
    // was ~9% of the time, and the game changes texture memory at its own pace (movies 30 fps).
    if (t.frame != s_frames && (!t.hashTb || tbNow() - t.hashTb >= kTbClock / 60)) {
        t.hashTb = tbNow();
        const u64 hsh = XXH3_64bits(host, bytes);
        if (hsh != t.hash) {
            t.hash = hsh;
            t.version++;
        }
        t.frame = s_frames;
    }
    id = t.id;
    version = t.version;
}

void prepareTextures() {
    for (u32 m = 0; m < 8; m++) {
        TexMap& t = s_tex[m];
        const u32 base = texRegBase(m);
        const u32 image3 = s_bp[base + 0x14];
        const u32 tlutReg = s_bp[base + 0x18];
        const u32 image0 = s_bp[base + 0x08];
        const u32 fmt = (image0 >> 20) & 0xF;
        // re-sent when the registers change, once a frame (contents may change behind
        // unchanged registers: movies, render targets), and for palettes when the palette bound
        // to them changed (a new load, or its Aurora slot taken by another's)
        const bool pal = isPalette(fmt);
        if (!t.dirty && t.frame == s_frames && !pal) continue;
        const u32 addr = (image3 & 0xFFFFFF) << 5;  // (24 bits as the SDK writes them: the 232 MiB heap extension)
        u8* host = addr ? physPtr(addr, 32) : nullptr;
        // (bound only for a texture there: binding takes one of Aurora's 16 palette slots)
        const u32 tlut = pal && host ? bindTlut(tlutReg) : 0;
        if (!t.dirty && t.frame == s_frames && tlut == t.tlutSlot && s_tlutSlots[tlut].id == t.tlutId) continue;
        t.dirty = false;
        t.frame = s_frames;
        t.tlutSlot = tlut;
        t.tlutId = pal && host ? s_tlutSlots[tlut].id : 0;
        if (!addr) continue;
        const u32 w = (image0 & 0x3FF) + 1, h = ((image0 >> 10) & 0x3FF) + 1;
        if (!host) continue;
        if (const auto it = s_copyDests.find(addr); it != s_copyDests.end() && it->second.checked != s_frames) {
            it->second.checked = s_frames;
            const u8* mem = physPtr(addr, it->second.bytes);
            const u64 hsh = mem ? XXH3_64bits(mem, it->second.bytes) : it->second.hash;
            if (hsh != it->second.hash) {  // see CopyDest
                CopyDest& c = it->second;
                const bool same = (w == c.w && h == c.h && texelBits(fmt) == c.bits) || s_dispDests.count(addr);
                static u32 logs = 0;
                if (logs < 50 && ++logs)
                    logf("gfx", "texture at %08X (%ux%u, %u bits): memory changed since an EFB copy (%ux%u, %u bits) went there: %s",
                         addr, w, h, texelBits(fmt), c.w, c.h, c.bits, same ? "still the copy" : "copy dropped");
                if (same) {
                    c.hash = hsh;
                } else {
                    s_copyDests.erase(it);
                    aur(GX_AURORA_DESTROY_COPY_TEX);
                    fifo::write_u64(reinterpret_cast<u64>(host));
                }
            }
        }
        const u32 mode0 = s_bp[base + 0x00], mode1 = s_bp[base + 0x04];
        const u32 minFilter = (mode0 >> 5) & 7;
        const bool mips = (minFilter == 1 || minFilter == 2 || minFilter == 5 || minFilter == 6) && ((mode1 >> 8) & 0xFF) > 0;
        static const bool logTex = envFlag("R2_TEX_LOG");
        if (logTex) {
            // with Dolphin's replacement name (tex1_<w>x<h>[_m]_<XXH64 of level 0>[_<palette>]_<fmt>)
            const u32 bytes0 = textureBytes(fmt, w, h, 1);
            const u8* all = physPtr(addr, bytes0);
            const u64 h64 = all ? XXH64(all, bytes0, 0) : 0;
            logf("tex", "map %u: %08X %ux%u fmt %u tlut %u mips %d mode0 %06X mode1 %06X: tex1_%ux%u%s_%016llx%s_%u", m, addr,
                 w, h, fmt, tlut, int(mips), mode0, mode1, w, h, mips ? "_m" : "", (unsigned long long)h64,
                 isPalette(fmt) ? "_<tlut>" : "", fmt);
        }
        {  // prompts baked into textures (button_icons.cpp; it only looks at a few sizes)
            const u32 bytes0 = textureBytes(fmt, w, h, 1);
            buttonIconsNoteTexture(fmt, w, h, physPtr(addr, bytes0), bytes0);
        }
        if (texdump::directory() && !s_copyDests.count(addr)) {  // R2_TEX_DUMP (tex_dump.cpp)
            const u8* all = physPtr(addr, textureBytes(fmt, w, h, 1));
            const u8* pal = nullptr;
            u32 entries = 0, palFmt = 0;
            if (isPalette(fmt)) {
                const auto it = s_tlutLoads.find(tlutReg & 0x3FF);
                if (it != s_tlutLoads.end()) {
                    entries = it->second.entries;
                    pal = physPtr(it->second.addr, entries * 2);
                    palFmt = (tlutReg >> 10) & 3;
                }
            }
            texdump::dump(fmt, w, h, mips, all, palFmt, pal, entries);
        }
        aur(GX_AURORA_LOAD_TEXOBJ);
        fifo::write_u8(u8(m));
        fifo::write_u64(reinterpret_cast<u64>(host));
        fifo::write_u32(w);
        fifo::write_u32(h);
        fifo::write_u32(fmt);
        fifo::write_u32(tlut);
        fifo::write_u8(mips ? 1 : 0);
        u32 id, version;
        const u32 levels = mips ? ((mode1 >> 8) & 0xFF) / 16 + 1 : 1;
        textureIdentity(addr, image0, mips, levels, host, id, version);
        fifo::write_u32(id);
        fifo::write_u32(version);
        // its glow mask (gfx/glow.cpp, Aurora patch 0040), sent when the map's glow changes
        glow::Bind gb;
        if (glow::any() && !s_copyDests.count(addr)) {
            const u32 bytes0 = textureBytes(fmt, w, h, 1);
            gb = glow::lookup(fmt, w, h, physPtr(addr, bytes0), bytes0, id, version);
        }
        if (!(gb == t.glowSent)) {
            t.glowSent = gb;
            aur(GX_AURORA_SET_GLOW);
            fifo::write_u8(u8(m));
            fifo::write_u32(gb.mask);
            fifo::write_f32(gb.r);
            fifo::write_f32(gb.g);
            fifo::write_f32(gb.b);
        }
    }
}

// ---------------------------------------------------------------------------------------
// EFB copies
// ---------------------------------------------------------------------------------------
// Inverse of GXSetTexCopyDst's encoding: format bits 3-6, intensity (bits 15-16 = 3), and a
// depth copy when the PE pixel format is Z24.
u32 copyFormat(u32 cp) {
    const u32 f = ((cp >> 4) & 7) | (((cp >> 3) & 1) << 3);
    const bool intensity = ((cp >> 15) & 3) == 3;
    const bool depth = (s_bp[0x43] & 7) == 3;
    if (depth) {
        switch (f) {
        case 0: return 0x30;            // GX_CTF_Z4
        case 1: case 8: return 0x11;    // GX_TF_Z8
        case 6: return 0x16;            // GX_TF_Z24X8
        case 9: return 0x39;            // GX_CTF_Z8M
        case 10: return 0x3A;           // GX_CTF_Z8L
        case 11: case 3: return 0x13;   // GX_TF_Z16
        case 12: return 0x3C;           // GX_CTF_Z16L
        default: return 0x16;
        }
    }
    if (intensity) {
        switch (f) {
        case 0: return 0;     // GX_TF_I4
        case 1: return 1;     // GX_TF_I8
        case 2: return 2;     // GX_TF_IA4
        case 3: return 3;     // GX_TF_IA8
        case 6: return 0x26;  // GX_CTF_YUVA8
        default: return 1;
        }
    }
    switch (f) {
    case 0: return 0x20;           // GX_CTF_R4
    case 1: case 8: return 0x28;   // GX_CTF_R8
    case 2: return 0x22;           // GX_CTF_RA4
    case 3: return 0x23;           // GX_CTF_RA8
    case 4: return 4;              // GX_TF_RGB565
    case 5: return 5;              // GX_TF_RGB5A3
    case 6: return 6;              // GX_TF_RGBA8
    case 7: return 0x27;           // GX_CTF_A8
    case 9: return 0x29;           // GX_CTF_G8
    case 10: return 0x2A;          // GX_CTF_B8
    case 11: return 0x2B;          // GX_CTF_RG8
    case 12: return 0x2C;          // GX_CTF_GB8
    default: return 6;
    }
}

// bytes an EFB copy of w x h texels takes in memory, by its texture format (copyFormat)
u32 copyBytes(u32 fmt, u32 w, u32 h) {
    const u32 bits = texelBits(fmt);
    const u32 bw = bits <= 8 ? 8 : 4, bh = bits == 4 ? 8 : 4, bytes = bits == 32 ? 64 : 32;
    return ((w + bw - 1) / bw) * ((h + bh - 1) / bh) * bytes;
}

void prepareCopy(u32 cp) {
    const u32 tl = s_bp[0x49], wh = s_bp[0x4A];
    const u32 left = tl & 0x3FF, top = (tl >> 10) & 0x3FF;
    const u32 w = (wh & 0x3FF) + 1, h = ((wh >> 10) & 0x3FF) + 1;
    if (cp & (1u << 14)) {  // to the XFB
        s_dispDests.insert((s_bp[0x4B] & 0xFFFFFF) << 5);  // (see CopyDest)
        aur(GX_AURORA_LOAD_DISP_COPY_SRC);
        fifo::write_u32(left);
        fifo::write_u32(top);
        fifo::write_u32(w);
        fifo::write_u32(h);
        return;
    }
    const bool half = (cp >> 9) & 1;
    const u32 dw = half ? (w + 1) / 2 : w, dh = half ? (h + 1) / 2 : h;
    const u32 dest = (s_bp[0x4B] & 0xFFFFFF) << 5;
    u8* host = physPtr(dest, 32);
    {
        CopyDest& d = s_copyDests[dest];
        const u32 fmt = copyFormat(cp);
        d.w = dw;
        d.h = dh;
        d.bits = texelBits(fmt);
        d.bytes = std::max(d.bytes, copyBytes(fmt, dw, dh));
        const u8* mem = physPtr(dest, d.bytes);
        if (!mem) mem = physPtr(dest, d.bytes = copyBytes(fmt, dw, dh));
        d.hash = mem ? XXH3_64bits(mem, d.bytes) : 0;
        d.checked = s_frames;
    }
    aur(GX_AURORA_LOAD_COPY_SRC);
    fifo::write_u32(left);
    fifo::write_u32(top);
    fifo::write_u32(w);
    fifo::write_u32(h);
    aur(GX_AURORA_LOAD_COPY_DST);
    fifo::write_u32(dw);
    fifo::write_u32(dh);
    fifo::write_u32(copyFormat(cp));
    fifo::write_u8(half ? 1 : 0);
    aur(GX_AURORA_LOAD_COPY_DEST);
    fifo::write_u64(reinterpret_cast<u64>(host));
}

// ---------------------------------------------------------------------------------------
// the stream
// ---------------------------------------------------------------------------------------
// R2_GX_DUMP=<frame>[,<count>]: write every command of those presented frames to
// build/gx_frame_<frame>.txt
FILE* s_dump = nullptr;
u64 s_dumpFrame = ~0ull;
u64 s_dumpCount = 1;  // R2_GX_DUMP=<first>[,<count>]
u64 s_dumpAtTb = 0;   // R2_GX_DUMP=t<seconds>[;t<seconds>...][,<count>]: frames after those times
std::vector<u64> s_dumpTimes;
u64 s_dumpLast = ~0ull;
// indexed XF loads seen in the dump: their memory is printed again when the dump closes, to
// compare what the GP read with what the CPU had written by the end of the frame
struct DumpedLoad {
    u32 addr, words;
};
std::vector<DumpedLoad> s_dumpLoads;

// A draw's whole index stream and the array entries it reads (offline decoding of models: positions, NBT3 normal
// triples, texcoords). Only when every attribute but the matrix indices is indexed (else the layout needs the VAT's
// direct sizes); up to 2000 vertices. Attributes: 0 POS, 1 NRM, 2-3 CLR0-1, 4-11 TEX0-7 (the s_arrays numbers).
void dumpDrawArrays(const u8* p, u32 n, u32 vs, u32 fmt) {
    if (!n || !vs) return;
    u32 type[12], width[12];
    u32 off = (s_vcdLo & 1) + u32(__builtin_popcount((s_vcdLo >> 1) & 0xFF));
    const bool nbt3 = (s_vatA[fmt] >> 31) && ((s_vatA[fmt] >> 9) & 1);
    for (u32 a = 0; a < 12; a++) {
        type[a] = a < 4 ? (s_vcdLo >> (9 + 2 * a)) & 3 : (s_vcdHi >> (2 * (a - 4))) & 3;
        if (type[a] == 1) return;  // (direct data)
        width[a] = type[a] ? (type[a] == 2 ? 1 : 2) * (a == 1 && nbt3 ? 3 : 1) : 0;
    }
    u32 sum = off;
    for (u32 a = 0; a < 12; a++) sum += width[a];
    if (sum != vs) return;
    fprintf(s_dump, "  LAYOUT mtxidx %u nbt3 %d vat %08X %08X %08X:", off, nbt3 ? 1 : 0, s_vatA[fmt], s_vatB[fmt], s_vatC[fmt]);
    for (u32 a = 0; a < 12; a++)
        if (type[a]) fprintf(s_dump, " a%u@%u x%u", a, off, width[a] / (type[a] == 2 ? 1 : 2)), off += width[a];
    fputc('\n', s_dump);
    const u32 count = std::min(n, 2000u);
    fprintf(s_dump, "  IDX %u:", count);
    for (u32 v = 0; v < count; v++) {
        fputs(v % 16 ? " |" : "\n   ", s_dump);
        for (u32 b = 0; b < vs; b++) fprintf(s_dump, " %02X", p[3 + v * vs + b]);
    }
    fputc('\n', s_dump);
    off = (s_vcdLo & 1) + u32(__builtin_popcount((s_vcdLo >> 1) & 0xFF));
    for (u32 a = 0; a < 12; a++) {
        if (!type[a]) continue;
        const u32 isz = type[a] == 2 ? 1 : 2, k = width[a] / isz;
        std::vector<u32> used;
        for (u32 v = 0; v < count; v++)
            for (u32 j = 0; j < k; j++) {
                const u8* ip = p + 3 + v * vs + off + j * isz;
                used.push_back(isz == 1 ? ip[0] : be16(ip));
            }
        std::sort(used.begin(), used.end());
        used.erase(std::unique(used.begin(), used.end()), used.end());
        const Array& arr = s_arrays[a];
        const u32 bytes = std::min(arr.stride ? arr.stride : 12u, 36u);
        fprintf(s_dump, "  ARR a%u base %08X stride %u:", a, arr.base, arr.stride);
        for (u32 idx : used) {
            fprintf(s_dump, " [%u]", idx);
            if (const u8* d = physPtr(arr.base + idx * arr.stride, bytes))
                for (u32 b = 0; b < bytes; b++) fprintf(s_dump, "%02X", d[b]);
        }
        fputc('\n', s_dump);
        off += width[a];
    }
}

void dumpCommand(const u8* p, u32 len) {
    const u8 op = p[0];
    if (op >= 0x80 && op < 0xC0) {
        const u32 n = be16(p + 1), vs = n ? (len - 3) / n : 0;
        fprintf(s_dump, "DRAW prim %02X fmt %u count %u vsize %u vcd %08X/%08X vat %08X %08X %08X:", op & 0xF8, op & 7, n,
                vs, s_vcdLo, s_vcdHi, s_vatA[op & 7], s_vatB[op & 7], s_vatC[op & 7]);
        for (u32 i = 3; i < len && i < 3 + 4 * vs && i < 67; i++) fprintf(s_dump, " %02X", p[i]);
        fputc('\n', s_dump);
        dumpDrawArrays(p, n, vs, op & 7);
    } else if (op == 0x61) {
        fprintf(s_dump, "BP %02X = %06X\n", p[1], be32(p + 1) & 0xFFFFFF);
    } else if (op == 0x08) {
        fprintf(s_dump, "CP %02X = %08X\n", p[1], be32(p + 2));
    } else if (op == 0x10) {
        const u32 h = be32(p + 1), cnt = (h >> 16) + 1, addr = h & 0xFFFF;
        fprintf(s_dump, "XF %04X x%u:", addr, cnt);
        for (u32 i = 0; i < cnt && i < 16; i++) {
            const u32 w = be32(p + 5 + 4 * i);
            float f;
            memcpy(&f, &w, 4);
            fprintf(s_dump, " %08X(%g)", w, f);
        }
        fputc('\n', s_dump);
    } else if (op == 0x20 || op == 0x28 || op == 0x30 || op == 0x38) {
        const u32 idx = be16(p + 1), cnt = (be16(p + 3) >> 12) + 1;
        const Array& a = s_arrays[12 + (op - 0x20) / 8];
        fprintf(s_dump, "LOAD_INDX %c idx %u len %u dst %03X from %08X:", 'A' + (op - 0x20) / 8, idx, cnt, be16(p + 3) & 0xFFF,
                a.base + idx * a.stride);
        if (const u8* d = physPtr(a.base + idx * a.stride, cnt * 4))
            for (u32 i = 0; i < cnt; i++) fprintf(s_dump, " %08X", be32(d + 4 * i));
        fputc('\n', s_dump);
        s_dumpLoads.push_back({a.base + idx * a.stride, cnt});
    } else {
        fprintf(s_dump, "OP %02X len %u\n", op, len);
    }
}

// --- scissor box offset ------------------------------------------------------------------
// GXSetScissorBoxOffset moves rendering in the EFB (EFB = screen - offset). Aurora only moves
// its scissor, so while an offset is active the bridge re-sends the projection with the same
// shift folded into its translation terms (the viewport itself must stay inside the target).
u32 s_xfVp[6] = {};    // XF 0x101A..0x101F: viewport scale x/y/z, origin x/y/z
u32 s_xfProj[7] = {};  // XF 0x1020..0x1026: projection p0..p5, type
bool s_projKnown = false;
s32 s_boxOffX = 0, s_boxOffY = 0;

float asFloat(u32 b) {
    float f;
    memcpy(&f, &b, 4);
    return f;
}
u32 asBits(float f) {
    u32 b;
    memcpy(&b, &f, 4);
    return b;
}

bool s_boxBiasSent = false;

// The SDK's screen bias. GXSetViewport, GXSetScissor and GXSetScissorBoxOffset add 340 in the
// USA release's 2001 SDK (viewport origin 660 for a full screen, scissor offset field 170) and
// 342 in the later SDK the European and Japanese releases were built with (662, 171); Aurora
// takes 340. Read as 340, the European disc's scissor offset looked like a 2-pixel box offset in
// every pass, and the projection shift that offset puts into every draw (sendProjection) made
// the engine glows fail Aurora's screen-position sprite test (an exact identity projection):
// they were laid out as HUD pieces, squeezed toward the middle or pinned to a screen edge
// (issues #84, #89). This is how much more than 340 the running release adds.
s32 sdkBiasExtra() {
    static s32 extra = -1;  // (known once the disc picked the release, before the game draws)
    if (extra < 0 && rt::regionId()[0]) extra = rt::regionUsa() ? 0 : 2;
    return extra < 0 ? 0 : extra;
}

// A BP write that is complete on its own (no pending mask from the game's stream).
void bpFull(u32 v) {
    fifo::write_u8(0x61);
    fifo::write_u32(0xFEFFFFFFu);
    fifo::write_u8(0x61);
    fifo::write_u32(v);
}

void sendScissor() {
    const u32 s0 = s_bp[0x20], s1 = s_bp[0x21];
    const s32 extra = sdkBiasExtra();  // (the box in Aurora's 340 convention)
    auto adj = [extra](u32 r, s32 off) { return u32(std::clamp(s32(r) - off - extra, 0, 2047)); };
    const u32 tp = adj(s0 & 0x7FF, s_boxOffY), lf = adj((s0 >> 12) & 0x7FF, s_boxOffX);
    const u32 bm = adj(s1 & 0x7FF, s_boxOffY), rt = adj((s1 >> 12) & 0x7FF, s_boxOffX);
    bpFull(0x20000000u | (lf << 12) | tp);
    bpFull(0x21000000u | (rt << 12) | bm);
}

// shiftX: orthographic draws moved by that much (NDC); mirror: orthographic draws reflected
// about x = axis (NDC): x' = 2 axis - x.
void sendProjection(float shiftX = 0.f, bool mirror = false, float axis = 0.f) {
    if (!s_projKnown) return;
    u32 pr[7];
    memcpy(pr, s_xfProj, sizeof pr);
    if (shiftX != 0.f && pr[6] != 0) pr[1] = asBits(asFloat(pr[1]) + shiftX);  // orthographic: NDC
    if (mirror && pr[6] != 0) {
        pr[0] = asBits(-asFloat(pr[0]));
        pr[1] = asBits(2.f * axis - asFloat(pr[1]));
    }
    if (s_boxOffX || s_boxOffY) {
        // screen = ndc * scale + origin: moving the screen by -off moves ndc by -off / scale.
        // Perspective: ndc = clip / w with w = -z, so the shift enters p1/p3 negated;
        // orthographic: w = 1 and it adds directly.
        const float sx = asFloat(s_xfVp[0]), sy = asFloat(s_xfVp[1]);
        const float dx = sx != 0.f ? -float(s_boxOffX) / sx : 0.f;
        const float dy = sy != 0.f ? -float(s_boxOffY) / sy : 0.f;
        const bool ortho = pr[6] != 0;
        pr[1] = asBits(asFloat(pr[1]) + (ortho ? dx : -dx));
        pr[3] = asBits(asFloat(pr[3]) + (ortho ? dy : -dy));
        if (s_copyLog)
            logf("gfx", "box offset %d,%d: %s projection p1 %g -> %g, p3 %g -> %g (viewport scale %g %g)", s_boxOffX,
                 s_boxOffY, ortho ? "ortho" : "persp", asFloat(s_xfProj[1]), asFloat(pr[1]), asFloat(s_xfProj[3]),
                 asFloat(pr[3]), sx, sy);
    }
    fifo::write_u8(0x10);
    fifo::write_u32((6u << 16) | 0x1020);
    for (u32 w : pr) fifo::write_u32(w);
}

// --- screen-space 2D ---------------------------------------------------------------------
// The targeting computer (cockpit view, Y) draws its orange screen as a 2D quad in 640x480
// screen units at corners the game projected from 3D with the camera's own projection, which
// widescreen already made wide: those are positions on the widened screen, and Aurora's 4:3
// layout for 2D squeezed the quad a second time (the screen came out narrower than its frame by
// the widening, and the targets it shows did not line up). hle_TargetingPass brackets that
// drawing with a BP write to an unused register (never forwarded); orthographic draws in
// screen units (not the identity projection: the centered reticle diamond keeps its shape)
// inside it go to Aurora as screen space (GX_AURORA_SET_SCREEN_SPACE_2D).
constexpr u8 kScreenSpaceMarker = 0x7E;
constexpr u32 kScreenSpaceMagic = 0x5C5200;
// hle_ReticleDraw's bracket (the flight reticle): every orthographic draw, the identity
// projection included - the reticle's own (issue #10)
constexpr u32 kScreenSpaceAllMagic = 0x5C5220;
bool s_screenSpaceWindow = false, s_screenSpaceAllWindow = false, s_screenSpaceSent = false;

void screenSpace2D() {
    const bool ortho = s_projKnown && s_xfProj[6] != 0;
    const bool want = ortho && ((s_screenSpaceWindow && asFloat(s_xfProj[0]) != 1.f) || s_screenSpaceAllWindow);
    if (want == s_screenSpaceSent) return;
    s_screenSpaceSent = want;
    static int logs = 0;
    if (s_copyLog && logs < 20) {
        logs++;
        logf("gfx", "screen-space 2D %s (projection p0 %g)", want ? "on" : "off", asFloat(s_xfProj[0]));
    }
    aur(GX_AURORA_SET_SCREEN_SPACE_2D);
    fifo::write_u8(want ? 1 : 0);
}

// --- movies filling the screen -------------------------------------------------------------
// Cutscene movies (the Death Star's explosion at the end of mission 1, the capital ship's in the
// Factor 5 intro) are quads in the 3D scene that cover the game's own view with some margin. A
// wider screen (or, for a letterboxed cinematic, a narrower one) showed the scene past their
// edges. hle_CutsceneVideoDraw brackets their drawing with BP writes to the unused register the
// targeting computer uses (another magic value); draws inside go to Aurora with
// GX_AURORA_SET_FILL_SCREEN: edges that stop inside the screen move out to it. The NDC shift a
// scissor box offset put into the projection (two-pass frames: sendProjection) goes along, so
// the frame's edges count, not the pass's.
constexpr u32 kFillMagic = 0x5C5210;
bool s_fillWindow = false, s_fillSent = false;
float s_fillShiftX = 0.f, s_fillShiftY = 0.f;

void fillScreen() {
    float dx = 0.f, dy = 0.f;
    if (s_fillWindow && (s_boxOffX || s_boxOffY)) {
        const float sx = asFloat(s_xfVp[0]), sy = asFloat(s_xfVp[1]);
        dx = sx != 0.f ? -float(s_boxOffX) / sx : 0.f;
        dy = sy != 0.f ? -float(s_boxOffY) / sy : 0.f;
    }
    if (s_fillWindow == s_fillSent && dx == s_fillShiftX && dy == s_fillShiftY) return;
    s_fillSent = s_fillWindow;
    s_fillShiftX = dx;
    s_fillShiftY = dy;
    aur(GX_AURORA_SET_FILL_SCREEN);
    fifo::write_u8(s_fillWindow ? 1 : 0);
    fifo::write_f32(dx);
    fifo::write_f32(dy);
}

// --- skyboxes from files --------------------------------------------------------------------
// A cube around the camera (skybox_files.cpp), drawn straight to Aurora at the marker's place in the
// stream. The game's projection stays; the viewport's depth range is squeezed to just in front of the
// cleared depth, so the cube is behind everything, and no depth is written. None of these writes
// go through onCommand, so the shadows still hold the game's state, and every register changed here
// is sent again from them afterwards.
SkyRequest s_skyQueue[64];
u32 s_skyNext = 0;

// --- sky tint --------------------------------------------------------------------------------------------------------
// sky::draw (sky.cpp) brackets a sky's drawing (the game's OBJsky and a skybox cube) with the markers
// kSkyTintMagic | skyTintQueue's number (open) and kSkyTintEnd (close) when the sky is tinted (environment.cpp, the
// fog colour at night). Inside, every pixel is mixed toward the tint colour by the tint amount with GX fog at a
// constant factor: orthographic linear fog with A = 0 gives fog = clamp(0 - C) = amount for any depth (Aurora's
// shader: fog = A * z - C, then mix(colour, fog colour, fog)). The game's own fog writes inside the window (OBJsky::Draw
// turns fog off first and back on at the end) only update the shadows; the window's end sends the shadowed fog again.
struct SkyTint {
    u32 rgb = 0;
    float amount = 0.f;
};
SkyTint s_tintQueue[16];
u32 s_tintNext = 0;
bool s_tintWindow = false;
SkyTint s_tint;

// a GX fog float: sign, 8-bit exponent, 11-bit mantissa (a float's top 20 bits)
u32 fogFloat(float f) { return asBits(f) >> 12; }

// Light added on top (blend x 1) must not take the fog's colour: it would be added too, over the whole quad, black
// parts of the picture included (explosions as pale squares in a foggy level, 2026-12-23). With black fog it only fades
// with the distance. (In a tinted sky the window's own fog stays.)
void addedFog(bool on) {
    if (s_tintWindow || !s_bpValid[0xF2]) return;
    bpFull(0xF2000000u | (on ? 0u : s_bp[0xF2] & 0xFFFFFF));
}

void sendTintFog() {
    const float a = std::clamp(s_tint.amount, 0.f, 1.f);
    bpFull(0xF1000000u | (1u << 20) | (2u << 21) | fogFloat(-a));  // orthographic linear, C = -amount
    bpFull(0xEE000000u);                                           // A = 0
    bpFull(0xF2000000u | (s_tint.rgb & 0xFFFFFF));
}

// --- scene light filter ----------------------------------------------------------------------------------------------
// environment.cpp's sun and ambient colours: the game's own light colours pass through here (XF loads), so a filter
// multiplies them on the way to Aurora (the shadows keep the game's values). The sun = every light object without
// distance attenuation (k1 = k2 = 0: the terrain's sun is light 7, GXInitLightDistAttn off); lights with attenuation
// (laser glow, explosions) keep their colour. Ambient = XF 0x100A / 0x100B (GXSetChanAmbColor). The filter changes at
// the marker kLightMagic | lightQueue's number, in order with the game's commands; the shadowed colours are sent again
// through the new filter there.
struct LightFilter {
    float sun[3] = {1.f, 1.f, 1.f};
    float amb[3] = {1.f, 1.f, 1.f};
    bool operator==(const LightFilter&) const = default;
};
LightFilter s_lightQueue[16];
u32 s_lightNext = 0;
LightFilter s_light;  // the filter in use (identity = the game's own light)

u32 scaleColour(u32 rgba, const float f[3]) {
    u32 out = rgba & 0xFF;  // (alpha as it is)
    for (int c = 0; c < 3; c++) {
        const u32 sh = 24 - 8 * c;
        const float v = float((rgba >> sh) & 0xFF) * f[c];
        out |= u32(std::clamp(v + 0.5f, 0.f, 255.f)) << sh;
    }
    return out;
}
bool isLightColour(u32 a) { return a >= 0x600 && a < 0x680 && (a & 15) == 3; }
bool isSunLight(u32 colourAddr) {  // (the light's k1 and k2, from the shadow: already updated by the load)
    const u32 base = colourAddr - 3;
    return (s_xfMem[base + 8] & 0x7FFFFFFF) == 0 && (s_xfMem[base + 9] & 0x7FFFFFFF) == 0;
}
// a glow light (laser glow, explosions): distance falloff, k1 or k2 above 0. A specular light has k2 below 0 (its
// shininess: the Maw gun sphere's reflection pass lights its env map with k 110 / 0 / -109, 2026-12-06: switched
// off as a glow light, the sphere came out black up close)
bool isGlowLight(u32 colourAddr) {
    const u32 base = colourAddr - 3;
    float k1, k2;
    memcpy(&k1, &s_xfMem[base + 8], 4), memcpy(&k2, &s_xfMem[base + 9], 4);
    return (std::isfinite(k1) && k1 > 0.f) || (std::isfinite(k2) && k2 > 0.f);
}
bool s_spaceLight = false;  // inside a kSpaceLightMagic window: the light filter is off
bool lightIdentity() { return s_spaceLight || s_light == LightFilter{}; }
// The lighting engine (lighting.h) draws the game's glow lights (point lights with distance falloff: laser glow,
// explosions) per pixel itself: while its pass runs (a custom level), their colours go to Aurora as black, so nothing is
// lit twice. The shadows keep the game's colours (noteLight reads them). Valid for the frame the pass ran and the next.
u64 s_lightingFrame = ~0ull;
bool gameLightsOff() { return s_lightingFrame != ~0ull && s_frames - s_lightingFrame <= 1; }
// the game's light colours go to Aurora as they are (no filter, no glow lights switched off)
bool lightPassthrough() { return lightIdentity() && !gameLightsOff(); }
// the word to send for XF address a holding the game's w
// A colour channel lit without a sun among its lights (chan ctrl 0x100E / 0x100F: bit 1 on, no light of mask bits 2-5
// and 11-14 a sun; e.g. 0x702, none at all): its ambient register is the material's whole base brightness, not the
// scene's ambient (the shiny models: the Death Star turrets' near model is texture x (channel 1 + shine), GX dump
// 2026-12-16; their far model is lit by the sun, light 0). So its ambient goes through the sun filter, as the far
// model's light does: a dark night ambient no longer turns those models' shaded sides black (Jade Moon). Glow lights
// (a lamp, laser glow, an explosion) may be in the mask: the game adds them to such a model when one is near (the DS2
// turrets' towers: 0x702 -> 0x70A, GX dump 2026-12-21), and they don't make the ambient the scene's. Channels with a
// sun keep the ambient filter.
bool ambientOnlyChannel(u32 chan) {
    const u32 ctrl = s_xfMem[0x100E + chan];
    if (!(ctrl & 2)) return false;
    const u32 mask = ((ctrl >> 2) & 15) | (((ctrl >> 11) & 15) << 4);
    for (u32 i = 0; i < 8; i++)
        if ((mask >> i & 1) && isSunLight(0x603 + 16 * i)) return false;
    return true;
}
bool s_ambientOnlyLogged = false;  // (once while a filter is on)
bool s_shinyLogged = false;         // (relightShiny's, the same)
u32 filteredXf(u32 a, u32 w) {
    if (gameLightsOff() && isLightColour(a) && isGlowLight(a)) return w & 0xFF;
    if (lightIdentity()) return w;
    if (a == 0x100A || a == 0x100B) {
        const u32 chan = a - 0x100A;
        if (!ambientOnlyChannel(chan)) return scaleColour(w, s_light.amb);
        const u32 out = scaleColour(w, s_light.sun);
        if (!s_ambientOnlyLogged)
            s_ambientOnlyLogged = true, logf("lighting", "ambient-only channel uses sun filter (chan %u ctrl %08X amb %08X -> %08X)",
                                             chan, s_xfMem[0x100E + chan], w, out);
        return out;
    }
    if (isLightColour(a) && isSunLight(a)) return scaleColour(w, s_light.sun);
    return w;
}
// (a chan ctrl or light load counts too: the ambient registers are sent again after it, ambientOnlyChannel may have
// changed: it reads the mask and whether its lights are suns)
bool xfTouchesLights(u32 addr, u32 cnt) {
    for (u32 a = addr; a < addr + cnt; a++)
        if (a == 0x100A || a == 0x100B || a == 0x100E || a == 0x100F || (a >= 0x600 && a < 0x680)) return true;
    return false;
}
void sendXfFiltered(u32 addr, u32 cnt) {
    fifo::write_u8(0x10);
    fifo::write_u32(((cnt - 1) << 16) | addr);
    for (u32 i = 0; i < cnt; i++) fifo::write_u32(filteredXf(addr + i, s_xfMem[addr + i]));
    // (a chan ctrl or a light changed: the ambient through the filter it needs now)
    if ((addr <= 0x100F && addr + cnt > 0x100E) || (addr < 0x680 && addr + cnt > 0x600)) {
        fifo::write_u8(0x10);
        fifo::write_u32((1u << 16) | 0x100A);
        for (u32 a = 0x100A; a <= 0x100B; a++) fifo::write_u32(filteredXf(a, s_xfMem[a]));
    }
}
void setLight(const LightFilter& f) {
    if (f == s_light) return;
    if (f == LightFilter{}) s_ambientOnlyLogged = s_shinyLogged = false;  // (the next custom level logs again)
    s_light = f;
    for (u32 a = 0x603; a < 0x680; a += 16) sendXfFiltered(a, 1);  // the colours as they are now, through it
    sendXfFiltered(0x100A, 2);
}

// inside kDepthWriteMagic's window: the z mode writes depth when it tests it, and no alpha test becomes alpha > 0x18
// (low: farther mip levels blur the leaves' alpha, and 0x60 thinned them out a short way off; 2026-12-12)
u32 zWriteValue(u8 reg, u32 v) {
    if (reg == 0x40 && (v & 1)) return v | 0x10;
    if (reg == 0xF3 && ((v >> 16) & 7) == 7 && ((v >> 19) & 7) == 7)  // (comp0 and comp1 ALWAYS: no test)
        return (v & ~(0xFFu | (7u << 16) | (3u << 22))) | 0x18u | (4u << 16);  // GREATER 0x18 AND ALWAYS
    return v;
}
// Shiny models in a custom level (the Death Star turrets' near model: both colour channels lit with an empty light mask,
// TEV texture x (channel 1 + shine by normal), GX dumps 2026-12-16; the DS2 turrets' towers, with a glow light or two
// when one is near): drawn sun-shaded like their far model instead.
// For each such draw (filter on, indexed normals, light 0 a sun): those channels get light 0 added, and the stages that
// sample a texture through a normal-based texgen (the shine map) lose their texture input; restored after the draw. The
// ambient registers keep filteredXf's ambient-only rule (the game's base brightness through the sun filter: through
// the map's night ambient it was black). Original levels and the space zone: no filter, never here.
// Only a draw with no sun in any channel. The ships have the sun in channel 0 (0x706) and their base brightness in
// channel 1 (0x702), for where the self-shadow test fails: light 0 there lit their shadows, and their canopy glass and
// droid dome, a blend towards the sky's reflection map (a normal texgen too), came out black without it (2026-12-23).
bool relightShiny() {
    if (lightIdentity() || !((s_vcdLo >> 11) & 3) || !isSunLight(0x603)) return false;
    const u32 nchan = std::min((s_bp[0] >> 4) & 7, 2u);
    u32 ctrl[2] = {s_xfMem[0x100E], s_xfMem[0x100F]};
    if (!nchan) return false;
    for (u32 ch = 0; ch < nchan; ch++) {
        if (!ambientOnlyChannel(ch)) return false;
        ctrl[ch] |= 4u;  // + light 0
    }
    fifo::write_u8(0x10);
    fifo::write_u32((1u << 16) | 0x100E);
    fifo::write_u32(ctrl[0]);
    fifo::write_u32(ctrl[1]);
    const u32 ntev = ((s_bp[0] >> 10) & 15) + 1;
    bool cut = false;
    for (u32 st = 0; st < ntev; st++) {
        const u32 tref = (s_bp[0x28 + st / 2] & 0xFFFFFF) >> (12 * (st & 1));
        if (!((tref >> 6) & 1)) continue;
        const u32 gen = s_xfMem[0x1040 + ((tref >> 3) & 7)];
        if (((gen >> 4) & 7) != 0 || ((gen >> 7) & 31) != 1) continue;  // (a regular texgen from the normal row)
        const u32 map = tref & 7, fmt = (s_bp[(map < 4 ? 0x88 : 0xA8) + (map & 3)] >> 20) & 15;
        if (fmt > 1) continue;  // (the shine map is I8; a colour one is a reflection)
        u32 cc = s_bp[0xC0 + 2 * st] & 0xFFFFFF;
        for (u32 f = 4; f < 16; f += 4) {  // inputs c, b, a: the texture's colour / alpha -> zero
            const u32 in = (cc >> f) & 15;
            if (in == 8 || in == 9) cc = (cc & ~(15u << f)) | (15u << f);
        }
        bpFull((u32(0xC0 + 2 * st) << 24) | cc);
        cut = true;
    }
    if (s_bpMask != 0xFFFFFF) bpFull(0xFE000000u | s_bpMask);
    if (!s_shinyLogged)
        s_shinyLogged = true, logf("lighting", "shiny model sun-shaded (chan ctrl %08X %08X, shine %s)", ctrl[0], ctrl[1], cut ? "cut" : "none");
    return true;
}
void relightRestore() {
    sendXfFiltered(0x100E, 2);  // (and the ambient registers after it)
    const u32 ntev = ((s_bp[0] >> 10) & 15) + 1;
    for (u32 st = 0; st < ntev; st++)
        if (s_bpValid[0xC0 + 2 * st]) bpFull((u32(0xC0 + 2 * st) << 24) | (s_bp[0xC0 + 2 * st] & 0xFFFFFF));
    if (s_bpMask != 0xFFFFFF) bpFull(0xFE000000u | s_bpMask);
}

void zWriteWindow(bool open) {
    if (open == s_zWriteWindow) return;
    s_zWriteWindow = open;
    for (const u8 reg : {u8(0x40), u8(0xF3)})  // (bpFull clears the mask first)
        if (s_bpValid[reg]) bpFull((u32(reg) << 24) | ((open ? zWriteValue(reg, s_bp[reg]) : s_bp[reg]) & 0xFFFFFF));
    if (s_bpMask != 0xFFFFFF) bpFull(0xFE000000u | s_bpMask);
}

void skyTintWindow(bool open, u32 n) {
    if (s_bpMask != 0xFFFFFF) bpFull(0xFEFFFFFF);  // (as skyCube)
    if (open) {
        s_tintWindow = true;
        s_tint = s_tintQueue[n & 15];
        sendTintFog();
    } else if (s_tintWindow) {
        s_tintWindow = false;
        for (u8 reg = 0xEE; reg <= 0xF2; reg++)
            if (s_bpValid[reg]) bpFull((u32(reg) << 24) | (s_bp[reg] & 0xFFFFFF));
            else if (reg == 0xF1) bpFull(0xF1000000);
    }
    if (s_bpMask != 0xFFFFFF) bpFull(0xFE000000u | s_bpMask);
}

// The horizon blend: a ring inside the cube (same matrix and depth range), drawn with vertex colours and alpha
// blending: solid from straight down to the horizon, fading to nothing meltTop above it, so the ground's fog meets the
// skybox without a hard edge (environment.cpp; the game's own sky has its own below-horizon layers). The caller puts
// every register back.
template <class Cp, class Xf1>
void skyHorizonBand(const SkyRequest& r, const Cp& cp, const Xf1& xf1) {
    cp(0x50, 0x2200);      // position and colour 0 direct
    cp(0x60, 0);
    cp(0x70, 0x40016009);  // format 0: XYZ f32, RGBA8
    xf1(0x1008, 0x1);      // one colour in, no texture coordinate
    xf1(0x1009, 1);
    xf1(0x103F, 0);
    xf1(0x100E, 0x1);  // colour 0 and alpha 0: the vertex's, no lighting
    xf1(0x1010, 0x1);
    bpFull(0x00000010);                                    // no texture coordinate, one colour, one TEV stage
    bpFull(0x28000000 | (s_bp[0x28] & 0xFFFC00) | 0x3F);  // stage 0: no texture, colour 0
    bpFull(0x41000000 | (s_bp[0x41] & 0x10) | 0x8 | 0x1 | (4u << 8) | (5u << 5));  // blend: source alpha, 1 - source alpha
    bpFull(0xC008FFFA);  // the vertex colour
    bpFull(0xC108FFD0);  // and alpha
    bpFull(0xF1000000);  // no fog
    constexpr u32 kSeg = 48;
    const float a = std::clamp(r.meltAmount, 0.f, 1.f) * 255.f;
    const float elev[4] = {-1.55f, -0.08f, 0.f, std::clamp(r.meltTop, 0.01f, 1.2f)};
    const u32 alpha[4] = {u32(a), u32(a), u32(a), 0};
    const float radius = r.dist * 0.9f;  // (inside the cube)
    fifo::write_u8(0x80);  // quads, format 0
    fifo::write_u16(u16(kSeg * 3 * 4));
    const auto vertex = [&](u32 row, u32 seg) {
        const float az = float(seg % kSeg) * (6.2831853f / float(kSeg));
        const float ce = std::cos(elev[row]);
        fifo::write_u32(asBits(ce * std::cos(az) * radius));
        fifo::write_u32(asBits(std::sin(elev[row]) * radius));
        fifo::write_u32(asBits(ce * std::sin(az) * radius));
        fifo::write_u32((r.meltRgb << 8) | alpha[row]);
    };
    for (u32 row = 0; row < 3; row++)
        for (u32 seg = 0; seg < kSeg; seg++) {
            vertex(row, seg);
            vertex(row, seg + 1);
            vertex(row + 1, seg + 1);
            vertex(row + 1, seg);
        }
    fifo::finish_draw();
}

// --- weather particles --------------------------------------------------------------------------------------------
// weather.cpp's quads, in camera space: position matrix 0 is the identity, the game's projection, viewport and fog
// stay. One 128 x 128 texture made here holds the six pictures (particleAtlas), or a batch uses a cloud deck picture
// (deckPicture). Each quad is lit by the frame's point lights (s_frameLights: laser bolts, explosions) at its middle.
// Every register changed is sent again from the shadows afterwards (as skyCube).
ParticleBatch s_particleQueue[16];
u32 s_particleNext = 0;
MeshBatch s_meshQueue[256];  // (weapon_models.cpp: meshes; 256: see kMeshMagic)
u32 s_meshNext = 0;

// The atlas: a 4 x 4 grid of 32 x 32 cells, white with alpha. 0 a rain streak (u across, v along), 1 a snowflake, 2 a
// fog puff, 3 a water bead, 4 a cloud wisp (a smooth round puff, 55% opaque in the middle), 5 solid (the white-out), 6 a
// glow (a hot core in a soft halo out to the edge, as Rebel Strike's glows/glwWhite: effects.cpp glow). GX RGBA8
// layout: 4 x 4 tiles, 32 bytes of A R, then 32 of G B.
const std::vector<u8>& particleAtlas() {
    static std::vector<u8> tex;
    if (!tex.empty()) return tex;
    constexpr int kSize = 128;
    std::vector<u8> alpha(kSize * kSize);
    for (int y = 0; y < kSize; y++)
        for (int x = 0; x < kSize; x++) {
            const int cell = (y / 32) * 4 + x / 32;
            const float u = (float(x % 32) + 0.5f) / 16.f - 1.f, v = (float(y % 32) + 0.5f) / 16.f - 1.f;  // -1..1
            const float r = std::sqrt(u * u + v * v);
            float a = 0.f;
            if (cell == 0) {  // a thin streak, soft across, tapering at both ends
                a = std::exp(-(u * u) / (0.08f * 0.08f)) * std::clamp(1.f - std::fabs(v), 0.f, 1.f) * 1.6f;
            } else if (cell == 1) {  // a flake: soft disc with six faint arms
                const float arms = 0.5f + 0.5f * std::cos(6.f * std::atan2(v, u));
                a = std::clamp(1.f - r / 0.55f, 0.f, 1.f) + 0.35f * arms * std::clamp(1.f - r, 0.f, 1.f);
            } else if (cell == 2) {  // a fog puff: smooth falloff, a little lumpy
                const float lump = 0.85f + 0.15f * std::sin(u * 7.f + 1.3f) * std::cos(v * 6.f + 0.7f);
                const float k = std::clamp(1.f - r * r, 0.f, 1.f);
                a = k * k * lump;
            } else if (cell == 3) {  // a water bead: a soft body and a bright highlight up and left of its middle
                const float hx = u + 0.3f, hy = v + 0.3f;
                a = 0.5f * std::clamp(1.f - r / 0.9f, 0.f, 1.f) + 0.7f * std::exp(-(hx * hx + hy * hy) / 0.05f);
            } else if (cell == 4) {  // a wisp: a smooth soft round puff, no texture (2026-12-06), 55% in the middle
                const float k = std::clamp(1.f - r, 0.f, 1.f);
                a = 0.55f * k * k * (3.f - 2.f * k);
            } else if (cell == 5) {
                a = 1.f;
            } else if (cell == 6) {
                const float k = std::clamp(1.f - r, 0.f, 1.f);
                a = std::exp(-r * r / 0.06f) + 0.75f * k * k;
            }
            alpha[size_t(y * kSize + x)] = u8(std::clamp(a, 0.f, 1.f) * 255.f + 0.5f);
        }
    tex.resize(kSize * kSize * 4);
    size_t o = 0;
    for (int ty = 0; ty < kSize; ty += 4)
        for (int tx = 0; tx < kSize; tx += 4) {
            for (int i = 0; i < 16; i++) tex[o++] = alpha[size_t((ty + i / 4) * kSize + tx + i % 4)], tex[o++] = 255;  // A R
            for (int i = 0; i < 16; i++) tex[o++] = 255, tex[o++] = 255;  // G B
        }
    return tex;
}

// The cloud decks (weather.cpp, the Rebel Strike look without the 3D clouds): two 512 x 512 tiling colour pictures,
// kind 1 a cumulus sea seen from above (lumpy bright tops, blue-grey shade between them, lit from one side), kind 2
// cirrus seen from below (feathery fibres on pale blue, their length set by streaks: 0 patchy .. 2 long). Both are
// opaque photos in Rebel Strike; its TEV turns the green channel into the alpha: clamp(4 x (green - cover)), so cover
// (0 - 255) sets the gaps. Here that alpha is baked in (4 / softness as the slope), redone when cover moves by 4 or the
// softness / streaks change (the version tells Aurora). Sent with all 10 mip levels (levels), box-filtered, so the far
// sheet blurs out instead of breaking into lines (2026-12-09: "fix the lines of the clouds").
constexpr int kDeckSize = 512;
const std::vector<u8>& deckPicture(int kind, float cover, float softness, float streaks, u32& version, u32& levels) {
    struct Pic {
        std::vector<u8> rgb;  // the colour photo (r g b per texel)
        std::vector<u8> tex;  // GX RGBA8 tiles, every mip level one after the other
        int rgbFor = -1, madeFor = -1;
        u32 made = 0;
    };
    static Pic pics[2];
    Pic& pic = pics[kind == 2 ? 1 : 0];
    constexpr int N = kDeckSize;
    constexpr u32 kLevels = 10;  // 512 .. 1
    levels = kLevels;
    const int streakStep = kind == 2 ? int(std::clamp(streaks, 0.f, 2.f) * 10.f + 0.5f) : 0;
    if (pic.rgb.empty() || pic.rgbFor != streakStep) {
        pic.rgbFor = streakStep, pic.madeFor = -1;
        const auto hash = [](int x, int y, u32 seed) {
            u32 h = u32(x) * 0x9E3779B1u ^ u32(y) * 0x85EBCA77u ^ seed * 0xC2B2AE3Du;
            h ^= h >> 15, h *= 0x2C1B3C6Du, h ^= h >> 12, h *= 0x297A2D39u, h ^= h >> 15;
            return float(h & 0xFFFF) / 65535.f;
        };
        // wrapped value noise, px cells across, py down; u, v 0..1 over the picture (quintic fade: no creases on the
        // cell lines, which showed as straight lines in the cirrus)
        const auto noise = [&](float u, float v, int px, int py, u32 seed) {
            const float fx = u * float(px), fy = v * float(py);
            const int ix = int(std::floor(fx)), iy = int(std::floor(fy));
            float tx = fx - float(ix), ty = fy - float(iy);
            tx = tx * tx * tx * (tx * (tx * 6.f - 15.f) + 10.f), ty = ty * ty * ty * (ty * (ty * 6.f - 15.f) + 10.f);
            const auto at = [&](int x, int y) { return hash(((x % px) + px) % px, ((y % py) + py) % py, seed); };
            const float a = at(ix, iy), b = at(ix + 1, iy), c = at(ix, iy + 1), d = at(ix + 1, iy + 1);
            return a + (b - a) * tx + (c - a + (a - b + d - c) * tx) * ty;
        };
        // wrapped cellular noise: the distance (in cells) to the nearest of one random point per cell
        const auto cellular = [&](float u, float v, int cells, u32 seed) {
            const float fx = u * float(cells), fy = v * float(cells);
            const int ix = int(std::floor(fx)), iy = int(std::floor(fy));
            float best = 9.f;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    const int cx = ((ix + dx) % cells + cells) % cells, cy = ((iy + dy) % cells + cells) % cells;
                    const float px = float(ix + dx) + hash(cx, cy, seed), py = float(iy + dy) + hash(cx, cy, seed + 100);
                    best = std::min(best, std::hypot(fx - px, fy - py));
                }
            return best;
        };
        // cirrus: fibres stretched along x by 1 + 3 x streaks (whole cells, so it still tiles), swept by a slow warp in
        // both directions; soft ridges (1 - (2n - 1)^2, no sharp crease) fading to plain puffs as streaks goes to 0
        const float s = float(streakStep) / 10.f;
        const int stretch = std::max(1, int(1.f + 3.f * s + 0.5f));
        const float ridge = std::clamp(s, 0.f, 1.f);
        std::vector<float> h(size_t(N) * N);
        for (int y = 0; y < N; y++)
            for (int x = 0; x < N; x++) {
                const float u = float(x) / N, v = float(y) / N;
                float value;
                if (kind != 2) {
                    // cumulus: round heaps (1 - the cellular distance, squared) at 5 sizes, on a slow swell that makes
                    // thicker and thinner regions
                    float sum = 0.f, amp = 1.f, total = 0.f;
                    for (int o = 0; o < 5; o++) {
                        const float w = std::clamp(1.f - cellular(u, v, 4 << o, u32(o + 1)), 0.f, 1.f);
                        sum += amp * w * w, total += amp, amp *= 0.5f;
                    }
                    const float mass = 0.6f * noise(u, v, 3, 3, 7) + 0.4f * noise(u, v, 6, 6, 8);
                    value = sum / total * (0.4f + 0.8f * mass);
                } else {
                    const float wu = 0.12f * (noise(u, v, 2, 2, 22) - 0.5f) + 0.04f * (noise(u, v, 5, 5, 23) - 0.5f);
                    const float wv = 0.06f * (noise(u, v, 3, 3, 21) - 0.5f) + 0.02f * (noise(u, v, 7, 7, 24) - 0.5f);
                    float sum = 0.f, amp = 1.f, total = 0.f;
                    // (no octave finer than 8 texels across the fibres: the old 2-texel ones were the lines)
                    for (int o = 0; o < 6; o++) {
                        const int px = 2 << o, py = px * stretch;
                        if (o > 0 && py > 64) break;
                        const float n = noise(u + wu, v + wv, px, py, u32(o + 31));
                        const float d = 2.f * n - 1.f;
                        sum += amp * ((1.f - d * d) * ridge + n * (1.f - ridge)), total += amp, amp *= 0.55f;
                    }
                    const float patch = 0.6f * noise(u, v, 4, 4, 41) + 0.4f * noise(u, v, 8, 8, 42);
                    const float lo = 0.4f + 0.15f * ridge;
                    value = std::pow(std::clamp((sum / total - lo) / 0.4f, 0.f, 1.f), 1.2f) *
                            std::clamp(patch * 1.6f - 0.25f, 0.f, 1.f);
                }
                h[size_t(y * N + x)] = value;
            }
        float lo = 1e9f, hi = -1e9f;
        for (float x : h) lo = std::min(lo, x), hi = std::max(hi, x);
        for (float& x : h) x = (x - lo) / std::max(hi - lo, 1e-6f);
        pic.rgb.resize(size_t(N) * N * 3);
        for (int y = 0; y < N; y++)
            for (int x = 0; x < N; x++) {
                const float t = h[size_t(y * N + x)];
                float r, g, b;
                if (kind != 2) {
                    // lit from up-left: brighter where the heap rises toward the light
                    const float gx = h[size_t(y * N + (x + 2) % N)] - h[size_t(y * N + (x + N - 2) % N)];
                    const float gy = h[size_t(((y + 2) % N) * N + x)] - h[size_t(((y + N - 2) % N) * N + x)];
                    const float light = std::clamp(0.6f - 6.f * (gx + gy), 0.f, 1.f);
                    const float k = std::clamp(t * 1.5f + 0.05f, 0.f, 1.f) * (0.55f + 0.45f * light);
                    // blue-grey shade (between the heaps) to bright white tops
                    r = 104.f + (250.f - 104.f) * k, g = 116.f + (251.f - 116.f) * k, b = 146.f + (255.f - 146.f) * k;
                } else {
                    // pale blue sky through the gaps, white fibres
                    r = 120.f + (246.f - 120.f) * t, g = 132.f + (248.f - 132.f) * t, b = 165.f + (255.f - 165.f) * t;
                }
                u8* c = &pic.rgb[size_t(y * N + x) * 3];
                c[0] = u8(r + 0.5f), c[1] = u8(g + 0.5f), c[2] = u8(b + 0.5f);
            }
    }
    const int coverStep = int(std::clamp(cover, 0.f, 255.f) / 4.f + 0.5f);
    const int softStep = int(std::clamp(softness, 0.25f, 4.f) * 20.f + 0.5f);
    const int key = coverStep * 1000 + softStep;
    if (key != pic.madeFor) {
        pic.madeFor = key, pic.made++;
        const float bias = float(coverStep) * 4.f, slope = 4.f / (float(softStep) / 20.f);
        // level 0 as floats (r g b a), then each level the 2 x 2 average of the one before
        std::vector<float> cur(size_t(N) * N * 4);
        for (size_t i = 0; i < size_t(N) * N; i++) {
            const u8* c = &pic.rgb[i * 3];
            cur[i * 4 + 0] = c[0], cur[i * 4 + 1] = c[1], cur[i * 4 + 2] = c[2];
            cur[i * 4 + 3] = std::clamp(slope * (float(c[1]) - bias), 0.f, 255.f);
        }
        pic.tex.clear();
        int w = N;
        for (u32 l = 0; l < kLevels; l++) {
            // GX RGBA8: 4 x 4 tiles of 64 bytes (16 A R pairs, then 16 G B pairs); levels under 4 wide padded
            const int tw = std::max(w, 4);
            for (int ty = 0; ty < tw; ty += 4)
                for (int tx = 0; tx < tw; tx += 4) {
                    const auto px = [&](int i) {
                        const int x = std::min(tx + i % 4, w - 1), y = std::min(ty + i / 4, w - 1);
                        return &cur[size_t(y * w + x) * 4];
                    };
                    for (int i = 0; i < 16; i++) {
                        const float* c = px(i);
                        pic.tex.push_back(u8(c[3] + 0.5f)), pic.tex.push_back(u8(c[0] + 0.5f));
                    }
                    for (int i = 0; i < 16; i++) {
                        const float* c = px(i);
                        pic.tex.push_back(u8(c[1] + 0.5f)), pic.tex.push_back(u8(c[2] + 0.5f));
                    }
                }
            if (w == 1) break;
            const int nw = w / 2;
            std::vector<float> next(size_t(nw) * nw * 4);
            for (int y = 0; y < nw; y++)
                for (int x = 0; x < nw; x++)
                    for (int k = 0; k < 4; k++)
                        next[size_t(y * nw + x) * 4 + k] =
                            0.25f * (cur[size_t((2 * y) * w + 2 * x) * 4 + k] + cur[size_t((2 * y) * w + 2 * x + 1) * 4 + k] +
                                     cur[size_t((2 * y + 1) * w + 2 * x) * 4 + k] + cur[size_t((2 * y + 1) * w + 2 * x + 1) * 4 + k]);
            cur.swap(next);
            w = nw;
        }
    }
    version = pic.made;
    return pic.tex;
}

struct FrameLight {
    float pos[3];
    float rgb[3];
    float k[3];
};
FrameLight s_frameLights[24];
u32 s_frameLightCount = 0;
u64 s_frameLightsFrame = ~0ull;

// a light object was loaded (XF 0x600 + 16 n): a point light (distance attenuation) is kept for the frame's particles
void noteLight(u32 n) {
    if (s_frameLightsFrame != s_frames) s_frameLightsFrame = s_frames, s_frameLightCount = 0;
    const u32 base = 0x600 + n * 16;
    const auto f = [&](u32 a) {
        float v;
        memcpy(&v, &s_xfMem[a], 4);
        return std::isfinite(v) ? v : 0.f;
    };
    const float k1 = f(base + 8), k2 = f(base + 9);
    if (k1 <= 0.f && k2 <= 0.f) return;  // (the sun and other lights without attenuation)
    const u32 c = s_xfMem[base + 3];
    if ((c & 0xFFFFFF00u) == 0) return;   // (black: an unused slot)
    FrameLight l{{f(base + 10), f(base + 11), f(base + 12)},
                 {float(c >> 24) / 255.f, float((c >> 16) & 0xFF) / 255.f, float((c >> 8) & 0xFF) / 255.f},
                 {f(base + 7), k1, k2}};
    for (u32 i = 0; i < s_frameLightCount; i++) {
        const FrameLight& o = s_frameLights[i];
        if (std::fabs(o.pos[0] - l.pos[0]) + std::fabs(o.pos[1] - l.pos[1]) + std::fabs(o.pos[2] - l.pos[2]) < 1.f) return;
    }
    if (s_frameLightCount < std::size(s_frameLights)) s_frameLights[s_frameLightCount++] = l;
}
void noteLights(u32 addr, u32 cnt) {
    for (u32 n = 0; n < 8; n++) {
        const u32 base = 0x600 + n * 16;
        if (addr <= base + 3 && addr + cnt > base + 3) noteLight(n);
    }
}

// The map's own light on the weather: the scene's ambient plus most of its sun (the lights without distance
// attenuation), as it stands when the player's craft has been drawn (or now). Per channel, 1 = a plain daylight scene.
// The level's light filter comes with each batch (ParticleBatch::light): rain at night goes dark, a swamp's green
// light tints it.
float s_sceneLight[3] = {1.f, 1.f, 1.f};
void noteSceneLight() {
    const auto ch = [](u32 rgba, int c) { return float((rgba >> (24 - 8 * c)) & 0xFF) / 255.f; };
    float sun[3] = {0, 0, 0};
    for (u32 n = 0; n < 8; n++) {
        const u32 base = 0x600 + n * 16;
        if (!isSunLight(base + 3)) continue;
        for (int c = 0; c < 3; c++) sun[c] = std::max(sun[c], ch(s_xfMem[base + 3], c));
    }
    for (int c = 0; c < 3; c++) {
        const float v = ch(s_xfMem[0x100A], c) + 0.6f * sun[c];  // (the map's own: the filter comes with the batch)
        s_sceneLight[c] = std::clamp(v, 0.08f, 1.25f);
    }
}

// The player's craft as drawn: hullCapture keeps the triangles of its opaque draws (depth tested and written) between
// the open and close markers, in camera space (weather.cpp: splashes that sit on the hull)
Hull s_hull;
u64 s_hullLightSerial = 0;  // (particles: the capture whose light they last used)
std::vector<float> s_hullBuild;
bool s_hullOpen = false;
// the Ship Editor's hull pick (pickWindow): one chosen object's opaque triangles, all of a frame's brackets
Hull s_pick;
std::vector<float> s_pickBuild, s_pickMtxBuild;  // (the pick's triangles and each one's position matrix)
bool s_pickOpen = false;
u64 s_pickBuildFrame = ~0ull, s_pickFrame = 0;
// model looks (gfx/wireframe.cpp): the draws of a model inside a kWireMagic window, kept instead of drawn
WireStyle s_wireQueue[256];
u32 s_wireNext = 0;
bool s_wireOpen = false;
u32 s_wireSlot = 0;
std::vector<float> s_wireTris;
// scorch marks (scorch.h, gfx/scorch_draw.cpp): the solid draws of a model inside a kScorchMagic window, drawn as they
// are and their triangles kept too; the marks are drawn over them at the close
ScorchSet s_scorchQueue[256];
u32 s_scorchNext = 0;
bool s_scorchOpen = false;
u32 s_scorchSlot = 0;
std::vector<float> s_scorchTris;
std::mutex s_snapMu;
std::vector<HullSnap> s_snapAnswers;  // (hullSnapAnswers)
// backdrop looks after the menu's video in a frame (kMovieMagic came first): kept with their projection and drawn just
// before the next frame's video instead. Per pass: a frame can be drawn in parts (the box offset: a top and a bottom
// half), each with its own video and its own models
struct LateBatch {
    MeshBatch b;
    u32 proj[7];
};
struct LatePass {
    s32 offX = 0, offY = 0;
    u64 movieFrame = ~0ull, lateFrame = ~0ull;
    std::vector<LateBatch> late;
};
std::array<LatePass, 4> s_latePasses;
LatePass& latePass() {  // the pass being drawn (by its box offset)
    LatePass* old = &s_latePasses[0];
    for (LatePass& p : s_latePasses) {
        if (p.offX == s_boxOffX && p.offY == s_boxOffY && p.movieFrame != ~0ull) return p;
        if (p.movieFrame == ~0ull || (old->movieFrame != ~0ull && p.movieFrame < old->movieFrame)) old = &p;
    }
    *old = LatePass{};
    old->offX = s_boxOffX, old->offY = s_boxOffY, old->movieFrame = ~0ull - 1;  // (taken; no video seen yet)
    return *old;
}
// A draw's vertices as the model has them: q 3 floats each, rows each one's position matrix (row in s_xfMtx). false: a
// draw this can't read (no positions, an index past the matrices, ...). span (optional): the bytes of the position
// array it read (null with positions in the draw itself).
struct ArraySpan {
    const u8* at = nullptr;
    u32 bytes = 0;
};
bool drawPositions(const u8* p, u32 len, std::vector<float>& q, std::vector<u8>& rows, ArraySpan* span = nullptr) {
    const u32 prim = p[0] & 0xF8, fmt = p[0] & 7, count = be16(p + 1);
    if (prim != 0x80 && prim != 0x90 && prim != 0x98 && prim != 0xA0) return false;
    if (count < 3) return false;
    const u32 vs = (len - 3) / count;
    const u32 A = s_vatA[fmt];
    const u32 posType = (s_vcdLo >> 9) & 3, compType = (A >> 1) & 7, comps = (A & 1) ? 3 : 2;
    const u32 cs = compSize(compType);
    if (!posType || !cs || comps != 3) return false;
    const float scale = 1.f / float(1u << ((A >> 4) & 0x1F));
    const bool perVertexMtx = s_vcdLo & 1;
    const u32 off = (perVertexMtx ? 1 : 0) + u32(__builtin_popcount((s_vcdLo >> 1) & 0xFF));
    q.resize(count * 3);
    rows.resize(count);
    u32 lo = ~0u, hi = 0;
    for (u32 i = 0; i < count; i++) {
        const u8* d = p + 3 + i * vs;
        const u32 row = perVertexMtx ? d[0] : (s_cpMtxA & 0x3F);
        if (row > 61) return false;
        rows[i] = u8(row);
        d += off;
        if (posType >= 2) {
            const u32 idx = posType == 2 ? d[0] : be16(d);
            lo = std::min(lo, idx), hi = std::max(hi, idx);
            d = physPtr(s_arrays[0].base + idx * s_arrays[0].stride, comps * cs);
            if (!d) return false;
        }
        for (u32 c = 0; c < 3; c++) {
            const u8* e = d + c * cs;
            float& w = q[i * 3 + c];
            switch (compType) {
            case 0: w = float(e[0]) * scale; break;
            case 1: w = float(s8(e[0])) * scale; break;
            case 2: w = float(be16(e)) * scale; break;
            case 3: w = float(s16(be16(e))) * scale; break;
            default: w = asFloat(be32(e)); break;
            }
        }
    }
    if (span && posType >= 2) {
        span->bytes = (hi - lo) * s_arrays[0].stride + comps * cs;
        span->at = physPtr(s_arrays[0].base + lo * s_arrays[0].stride, span->bytes);
        if (!span->at) return false;
    }
    return true;
}
// one vertex through its position matrix
inline void toCamera(const float* m, const float* q, float* w) {
    for (u32 r = 0; r < 3; r++) w[r] = m[r * 4] * q[0] + m[r * 4 + 1] * q[1] + m[r * 4 + 2] * q[2] + m[r * 4 + 3];
}
// tri(a, b, c) for each triangle of a primitive of count vertices
template <class Tri>
void forTriangles(u32 prim, u32 count, const Tri& tri) {
    if (prim == 0x80)
        for (u32 i = 0; i + 3 < count; i += 4) tri(i, i + 1, i + 2), tri(i, i + 2, i + 3);
    else if (prim == 0x90)
        for (u32 i = 0; i + 2 < count; i += 3) tri(i, i + 1, i + 2);
    else if (prim == 0x98)
        for (u32 i = 0; i + 2 < count; i++) (i & 1) ? tri(i + 1, i, i + 2) : tri(i, i + 1, i + 2);
    else
        for (u32 i = 1; i + 1 < count; i++) tri(0, i, i + 1);
}
inline float triNormal2(const float* pa, const float* pb, const float* pc) {  // (twice its area, squared)
    const float e1[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]}, e2[3] = {pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
    const float n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
    return n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
}
// A draw's triangles in camera space (its position matrices; 9 floats a triangle, degenerate ones left out), appended
// to out until it holds maxFloats. mtx (optional): each triangle's position matrix (its first vertex's, camera space,
// 3x4 rows: 12 floats a triangle). false: a draw drawPositions can't read.
bool drawTriangles(const u8* p, u32 len, std::vector<float>& out, size_t maxFloats, std::vector<float>* mtx = nullptr) {
    static std::vector<float> v;
    static std::vector<u8> rows;
    if (out.size() > maxFloats || !drawPositions(p, len, v, rows)) return false;
    const u32 count = u32(rows.size());
    for (u32 i = 0; i < count; i++) {
        const float q[3] = {v[i * 3], v[i * 3 + 1], v[i * 3 + 2]};
        toCamera(&s_xfMtx[rows[i] * 4], q, &v[i * 3]);
    }
    forTriangles(p[0] & 0xF8, count, [&](u32 a, u32 b, u32 c) {
        const float *pa = &v[a * 3], *pb = &v[b * 3], *pc = &v[c * 3];
        if (triNormal2(pa, pb, pc) < 1e-10f) return;  // (degenerate)
        const size_t o = out.size();  // (one grow a triangle, not three range inserts: perf 2026-12-11)
        out.resize(o + 9);
        float* w = out.data() + o;
        std::memcpy(w, pa, 12), std::memcpy(w + 3, pb, 12), std::memcpy(w + 6, pc, 12);
        if (mtx) mtx->insert(mtx->end(), &s_xfMtx[rows[a] * 4], &s_xfMtx[rows[a] * 4] + 12);
    });
    return true;
}

void pickCapture(const u8* p, u32 len) {
    if (!s_projKnown || s_xfProj[6] != 0) return;  // (a perspective view only)
    const u32 z = s_bp[0x40];
    if (!(z & 1) || !(z & 0x10)) return;  // (glass, glows: not written to depth)
    drawTriangles(p, len, s_pickBuild, 9 * 200000, &s_pickMtxBuild);
}

void hullCapture(const u8* p, u32 len) {
    if (!s_projKnown || s_xfProj[6] != 0) return;  // (a perspective view only)
    const u32 z = s_bp[0x40];
    if (!(z & 1) || !(z & 0x10)) return;  // (glass, glows: not written to depth)
    drawTriangles(p, len, s_hullBuild, 9 * 30000);
}

// The lighting engine's sun shadows (lighting.h): the triangles of the pass's solid models, camera space, for the
// shadow maps at the lighting marker. Kept while the engine runs (its last pass was this frame or the one before),
// from a pass's start (the copy that ended the one before) to its lighting marker: what is drawn after the marker
// (effects, the cockpit, the target display's model, drawn close to its own camera) and other passes' views would
// cast shadows in the wrong places. Solid means depth tested and
// written, not blended and without an alpha test (cut-out leaves would cast whole squares). Left out too: the game's
// sky draw (sky.cpp's window: drawn after the ground, round the game's camera, which in the editor is the parked player,
// it cast the dome-shaped shadow), draws that sit on the camera (their matrix has no translation: the far mountains,
// which cast the mountains' outline), triangles farther than the shadows reach (shadowCasterReach) and triangles with
// an edge over 1500 (backdrops).
constexpr size_t kMaxShadowFloats = 9 * 400000;
// A draw's geometry kept between frames (perf 2026-12-23: reading every solid draw's vertices again each frame was over
// 2 ms in a big space battle). Key: the draw's bytes, its vertex format and its position array. The array's own bytes
// are hashed again every half second or less, and every frame once they have been seen to change (a model animated in place).
struct ShadowGeom {
    std::vector<float> pos;  // 3 a vertex, model space
    std::vector<u8> rows;    // each vertex's matrix (empty: the draw's current one)
    std::vector<u16> tri;    // 3 a triangle, degenerate ones left out
    float half[3] = {};                           // its box, half its size (its middle: mid)
    float mid[3] = {}, radius = 0.f, edge = 0.f;  // a sphere round it, its longest edge
    ArraySpan span;
    u64 spanHash = 0, used = 0, checked = 0;
    u32 tris = 0, stored = kNoShadowMesh, storedGen = 0;  // (lighting.h shadowStoreAdd)
    bool moving = false, readable = false;
    size_t bytes() const { return sizeof(*this) + pos.capacity() * 4 + rows.capacity() + tri.capacity() * 2; }
};
std::unordered_map<u64, ShadowGeom> s_shadowGeom;
size_t s_shadowGeomBytes = 0;
u64 s_shadowGeomSwept = 0;
constexpr size_t kShadowGeomCap = 96u << 20;
constexpr u64 kShadowGeomKeep = 300, kShadowGeomCheck = 64;  // (frames)

void shadowGeomBuild(ShadowGeom& g, const u8* p, u32 len) {
    g.pos.clear(), g.rows.clear(), g.tri.clear();
    g.span = {};
    g.readable = drawPositions(p, len, g.pos, g.rows, &g.span);
    if (!g.readable) return;
    g.spanHash = g.span.at ? XXH3_64bits(g.span.at, g.span.bytes) : 0;
    const u32 count = u32(g.rows.size());
    if (!(s_vcdLo & 1)) g.rows.clear();
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (u32 i = 0; i < count * 3; i++) lo[i % 3] = std::min(lo[i % 3], g.pos[i]), hi[i % 3] = std::max(hi[i % 3], g.pos[i]);
    for (int c = 0; c < 3; c++) g.mid[c] = (lo[c] + hi[c]) * 0.5f, g.half[c] = (hi[c] - lo[c]) * 0.5f;
    const auto dist2 = [](const float* a, const float* b) {
        return (a[0] - b[0]) * (a[0] - b[0]) + (a[1] - b[1]) * (a[1] - b[1]) + (a[2] - b[2]) * (a[2] - b[2]);
    };
    float r2 = 0.f, e2 = 0.f;
    for (u32 i = 0; i < count; i++) r2 = std::max(r2, dist2(&g.pos[i * 3], g.mid));
    forTriangles(p[0] & 0xF8, count, [&](u32 a, u32 b, u32 c) {
        const float *pa = &g.pos[a * 3], *pb = &g.pos[b * 3], *pc = &g.pos[c * 3];
        if (triNormal2(pa, pb, pc) < 1e-14f) return;
        e2 = std::max({e2, dist2(pa, pb), dist2(pb, pc), dist2(pc, pa)});
        g.tri.push_back(u16(a)), g.tri.push_back(u16(b)), g.tri.push_back(u16(c));
    });
    g.radius = std::sqrt(r2), g.edge = std::sqrt(e2);
    g.tris = u32(g.tri.size() / 3);
    g.stored = kNoShadowMesh;
}

// what most draws need of their geometry, in one cache line (thousands of lookups a frame): good until frame checkAt
struct ShadowHot {
    u64 key = 0;  // (0: free)
    float mid[3], half[3], radius, edge;
    u32 tris, stored, storedGen, checkAt;  // (stored: kNoShadowMesh = the slow way, shadowGeom)
};
static_assert(sizeof(ShadowHot) == 56);
struct alignas(64) ShadowHotSlot : ShadowHot {};
std::vector<ShadowHotSlot> s_shadowHot(1u << 14);
u32 s_shadowHotUsed = 0;
ShadowHot& shadowHot(u64 key) {  // its slot, or a free one for it
    if (s_shadowHotUsed * 2 > s_shadowHot.size()) {  // (half full: start over, bigger while that is cheap)
        const size_t n = std::min<size_t>(s_shadowHot.size() * 2, 1u << 17);
        s_shadowHot.assign(n, {});
        s_shadowHotUsed = 0;
    }
    const size_t mask = s_shadowHot.size() - 1;
    size_t i = key & mask;
    while (s_shadowHot[i].key && s_shadowHot[i].key != key) i = (i + 1) & mask;
    return s_shadowHot[i];
}

u64 shadowKey(const u8* p, u32 len) {
    // (a long indexed draw by its ends and its length: two that differ only in between don't happen)
    const bool ends = len > 64 && ((s_vcdLo >> 9) & 3) >= 2;
    u8 b[88];
    const u32 state[6] = {s_vcdLo, s_vatA[p[0] & 7], s_arrays[0].base, s_arrays[0].stride, len, u32(ends)};
    std::memcpy(b, state, 24);
    if (ends) std::memcpy(b + 24, p, 32), std::memcpy(b + 56, p + len - 32, 32);
    const u64 key = ends ? XXH3_64bits(b, sizeof b) : XXH3_64bits_withSeed(p, len, XXH3_64bits(b, 24));
    return key ? key : 1;
}

ShadowGeom& shadowGeom(const u8* p, u32 len, u64 key) {
    if (s_frames - s_shadowGeomSwept > kShadowGeomKeep || s_shadowGeomBytes > kShadowGeomCap) {
        if (s_shadowGeomBytes > kShadowGeomCap) s_shadowGeom.clear();
        std::erase_if(s_shadowGeom, [](const auto& e) { return s_frames - e.second.used > kShadowGeomKeep; });
        s_shadowGeomBytes = 0;
        for (const auto& e : s_shadowGeom) s_shadowGeomBytes += e.second.bytes();
        s_shadowGeomSwept = s_frames;
    }
    const auto [it, fresh] = s_shadowGeom.try_emplace(key);
    ShadowGeom& g = it->second;
    g.used = s_frames;
    if (!fresh) {
        if (!g.span.at || g.checked == s_frames) return g;
        if (!g.moving && s_frames - g.checked < kShadowGeomCheck / 2) return g;  // (shadowCapture asks when it is due)
        g.checked = s_frames;
        if (XXH3_64bits(g.span.at, g.span.bytes) == g.spanHash) return g;
        g.moving = true;
        s_shadowGeomBytes -= std::min(s_shadowGeomBytes, g.bytes());
    }
    shadowGeomBuild(g, p, len);
    g.checked = s_frames;
    s_shadowGeomBytes += g.bytes();
    return g;
}

void shadowCapture(const u8* p, u32 len) {
    if (s_shadowHold || !gameLightsOff() || s_shadowCasters.loose.size() >= kMaxShadowFloats) return;
    const float reach = shadowCasterReach();
    if (!(reach > 0.f) || !s_projKnown || s_xfProj[6] != 0) return;
    const u32 z = s_bp[0x40];
    if (!(z & 1) || !(z & 0x10) || (s_bp[0x41] & 1) || s_tintWindow) return;
    if (!(s_bp[0x41] & 8)) return;  // (colour not written: a depth-only draw, nothing you see)
    const u32 ac = s_bp[0xF3];
    if (((ac >> 16) & 7) != 7 || ((ac >> 19) & 7) != 7) return;  // (an alpha test: cut-outs)
    if (s_skyWindow) {  // the sky (sky.cpp): drawn after the ground round the game's camera, it cast the dome
        s_passSkyDraws++;
        return;
    }
    {  // on the camera: the first vertex's matrix (or the draw's) moves nothing
        const u32 row = (s_vcdLo & 1) ? (len > 3 ? p[3] : 0u) : (s_cpMtxA & 0x3F);
        if (row > 61) return;
        const float* m = &s_xfMtx[row * 4];
        if (m[3] * m[3] + m[7] * m[7] + m[11] * m[11] < 1.f) return;
    }
    const u64 key = shadowKey(p, len);
    ShadowHot& h = shadowHot(key);
    ShadowGeom* slow = nullptr;
    if (h.key != key || s32(h.checkAt - u32(s_frames)) <= 0 || (h.tris && (h.stored == kNoShadowMesh || h.storedGen != shadowStoreGeneration()))) {
        ShadowGeom& g = shadowGeom(p, len, key);
        slow = &g;
        const bool still = g.readable && g.rows.empty() && !g.moving;  // one matrix, and it keeps still: from the store
        if (still && g.tris && (g.stored == kNoShadowMesh || g.storedGen != shadowStoreGeneration())) {
            static std::vector<float> xyz;
            xyz.clear();
            for (const u16 i : g.tri) xyz.insert(xyz.end(), &g.pos[i * 3u], &g.pos[i * 3u] + 3);
            g.stored = shadowStoreAdd(xyz);
            g.storedGen = shadowStoreGeneration();
        }
        if (h.key != key) s_shadowHotUsed++;
        h.key = key;
        std::copy(g.mid, g.mid + 3, h.mid), std::copy(g.half, g.half + 3, h.half);
        h.radius = g.radius, h.edge = g.edge;
        h.tris = g.readable ? g.tris : 0;
        h.stored = still ? g.stored : kNoShadowMesh, h.storedGen = g.storedGen;
        // (staggered by the key, so a level's models aren't all checked in one frame)
        h.checkAt = u32(s_frames + kShadowGeomCheck / 2 + (key >> 32) % (kShadowGeomCheck / 2));
    }
    if (!h.tris) return;
    if (h.stored != kNoShadowMesh) {
        const float* m = &s_xfMtx[(s_cpMtxA & 0x3F) * 4];
        float grow = 0.f;  // how much the matrix can lengthen anything (exact without shear)
        for (int a = 0; a < 3; a++) {
            float sum = 0.f;
            for (int b = 0; b < 3; b++) sum += std::fabs(m[a] * m[b] + m[4 + a] * m[4 + b] + m[8 + a] * m[8 + b]);
            grow = std::max(grow, sum);
        }
        grow = std::sqrt(grow) * 1.0001f;
        float at[3];
        toCamera(m, h.mid, at);
        const float d = std::sqrt(at[0] * at[0] + at[1] * at[1] + at[2] * at[2]), r = h.radius * grow;
        if (d - r >= reach) return;
        const u32 clip = d + r < reach && h.edge * grow < 1500.f ? 0u : 1u;
        // (a model's draws share a matrix: sent once)
        std::vector<float>& mtx = s_shadowCasters.mtx;
        if (mtx.empty() || std::memcmp(&mtx[mtx.size() - 12], m, 48)) mtx.insert(mtx.end(), m, m + 12);
        const u32 row = u32(mtx.size() / 12 - 1);
        for (u32 t = 0; t < h.tris; t += ShadowCasters::kChunkTris)
            s_shadowCasters.chunks.push_back({h.stored + t, std::min(ShadowCasters::kChunkTris, h.tris - t), row, clip});
        const float deep = -at[2] + std::fabs(m[8]) * h.half[0] + std::fabs(m[9]) * h.half[1] + std::fabs(m[10]) * h.half[2];
        s_shadowCasters.depth = std::max(s_shadowCasters.depth, std::min(deep, reach));
        if (r > s_passBigR && !clip) {
            s_passBigR = r;
            for (int c = 0; c < 3; c++) s_passBig[c] = at[c];
        }
        return;
    }
    const ShadowGeom& g = *slow;  // (nothing stored: always the slow way)
    // loose triangles, without those past the reach
    static std::vector<float> v;
    const u32 count = u32(g.pos.size() / 3);
    v.resize(g.pos.size());
    for (u32 i = 0; i < count; i++)
        toCamera(&s_xfMtx[(g.rows.empty() ? s_cpMtxA & 0x3F : g.rows[i]) * 4], &g.pos[i * 3], &v[i * 3]);
    std::vector<float>& out = s_shadowCasters.loose;
    const size_t from = out.size();
    out.resize(from + g.tri.size() * 3);
    const float r2 = reach * reach;
    size_t keep = from;
    float lo[3] = {1e30f, 1e30f, 1e30f}, hi[3] = {-1e30f, -1e30f, -1e30f};
    for (size_t t = 0; t < g.tri.size(); t += 3) {
        float* q = &out[keep];
        for (int k = 0; k < 3; k++) std::memcpy(q + k * 3, &v[g.tri[t + k] * 3u], 12);
        bool inside = true;
        for (int k = 0; k < 3 && inside; k++) {
            inside = q[k * 3] * q[k * 3] + q[k * 3 + 1] * q[k * 3 + 1] + q[k * 3 + 2] * q[k * 3 + 2] < r2;
            const float* e = &q[((k + 1) % 3) * 3];
            const float dx = e[0] - q[k * 3], dy = e[1] - q[k * 3 + 1], dz = e[2] - q[k * 3 + 2];
            inside = inside && dx * dx + dy * dy + dz * dz < 1500.f * 1500.f;
        }
        if (!inside) continue;
        for (int k = 0; k < 9; k++) lo[k % 3] = std::min(lo[k % 3], q[k]), hi[k % 3] = std::max(hi[k % 3], q[k]);
        keep += 9;
    }
    out.resize(keep);
    if (keep == from) return;
    s_shadowCasters.depth = std::max(s_shadowCasters.depth, -lo[2]);
    float r = 0.f;
    for (int c = 0; c < 3; c++) r += (hi[c] - lo[c]) * (hi[c] - lo[c]) * 0.25f;
    if (r = std::sqrt(r); r > s_passBigR) {
        s_passBigR = r;
        for (int c = 0; c < 3; c++) s_passBig[c] = (hi[c] + lo[c]) * 0.5f;
    }
}
void shadowPassEnd() {  // a copy: the next pass starts
    shadowStoreNextPass();
    s_shadowCasters.clear();
    s_shadowHold = false;
    s_passSkyDraws = 0;
    s_passBigR = 0.f;
}
void secondViewWindow(bool open) {
    fifo::drain();  // (Aurora's GX state up to this point in the stream)
    if (open) {
        s_secondView = true;
        s_secondViewPass = ext::secondViewOpen();
        return;
    }
    if (!s_secondView) return;
    ext::secondViewClose(s_secondViewPass);
    s_secondView = s_secondViewPass = false;
}
void pickWindow(bool open) {
    if (!open) {
        s_pickOpen = false;
        return;
    }
    if (s_pickBuildFrame != s_frames) {  // (a new frame: the last one's triangles are the pick's now)
        if (!s_pickBuild.empty()) {
            s_pick.tri.swap(s_pickBuild);
            s_pick.mtx.swap(s_pickMtxBuild);
            s_pick.serial++;
            s_pickFrame = s_pickBuildFrame;
        }
        s_pickBuild.clear(), s_pickMtxBuild.clear();
        s_pickBuildFrame = s_frames;
    }
    s_pickOpen = true;
}
void meshes(const MeshBatch& b);  // (below)
// A model with scorch marks (scorch.h): its solid draws' triangles (camera space, depth written ones only: no glass,
// glows or fading parts) kept as they are drawn
void scorchCapture(const u8* p, u32 len) {
    if (!s_projKnown || s_xfProj[6] != 0) return;  // (a perspective view only)
    const u32 z = s_bp[0x40];
    if (!(z & 1) || !(z & 0x10)) return;  // (not written to depth)
    drawTriangles(p, len, s_scorchTris, 9 * 150000);
}
// open: start keeping; close: the marks over the kept triangles (gfx/scorch_draw.cpp), with the projection of the moment
void scorchWindow(u32 raw) {
    if ((raw & 0xFFFFFF) != kScorchEnd) {
        s_scorchOpen = !s_secondView && !cinematicSkip();
        s_scorchSlot = raw & 255;
        s_scorchTris.clear();
        return;
    }
    if (!s_scorchOpen) return;
    s_scorchOpen = false;
    if (s_scorchTris.empty() || !s_projKnown || s_xfProj[6] != 0) return;
    for (HullSnap a : s_scorchQueue[s_scorchSlot].snaps) {
        if (!scorch::nearest(s_scorchTris, a.c)) continue;
        std::lock_guard lk(s_snapMu);
        if (s_snapAnswers.size() < 1024) s_snapAnswers.push_back(a);
    }
    static std::vector<MeshBatch> batches;
    batches.clear();
    scorch::build(s_scorchQueue[s_scorchSlot], s_scorchTris, batches);
    for (const MeshBatch& b : batches) meshes(b);
}
// A model with a look (model_look.h): open keeps its draws' triangles (camera space) instead of drawing them; close
// draws them the look's way (gfx/wireframe.cpp: hidden faces, fill, lines) with the projection of the moment
void wireWindow(u32 raw) {
    if ((raw & 0xFFFFFF) != kWireEnd) {
        s_wireOpen = !s_secondView && !cinematicSkip();
        s_wireSlot = raw & 255;
        s_wireTris.clear();
        return;
    }
    if (!s_wireOpen) return;
    s_wireOpen = false;
    if (s_wireTris.empty() || !s_projKnown) return;
    static std::vector<MeshBatch> batches;
    batches.clear();
    const WireStyle& st = s_wireQueue[s_wireSlot];
    wire::build(st, s_wireTris, s_xfProj[6] != 0, asFloat(s_xfProj[0]), batches);
    LatePass* pass = st.backdrop ? &latePass() : nullptr;
    const bool late = pass && pass->movieFrame == s_frames;  // (the video is already on screen: under it next frame)
    if (late && pass->lateFrame != s_frames) pass->late.clear(), pass->lateFrame = s_frames;
    static bool logged = false;
    if (st.backdrop && !logged) {
        logged = true;
        logf("gfx", "backdrop look: drawn %s the menu video", late ? "after (moved to just before the next frame's)" : "before");
    }
    for (MeshBatch& b : batches) {
        if (st.backdrop) {  // (no depth at all: over everything drawn before, under everything drawn after)
            if (b.fx == 3) continue;  // (hidden faces need depth)
            b.noDepth = true;
        }
        if (!late) {
            meshes(b);
            continue;
        }
        LateBatch k{std::move(b), {}};
        std::memcpy(k.proj, s_xfProj, sizeof k.proj);
        pass->late.push_back(std::move(k));
    }
}
// The menu's video about to be drawn (kMovieMagic, lua_menu.cpp hle_MovieDraw): the pass's first one in a frame gets the
// backdrop looks the same pass kept for it the frame before, with the projection they were made in
void movieMarker() {
    LatePass& p = latePass();
    if (p.movieFrame == s_frames) return;
    p.movieFrame = s_frames;
    static bool logged = false;
    if (!logged) logged = true, logf("gfx", "menu video drawn (MovieDraw? 7FD30D98)");
    if (p.late.empty() || p.lateFrame + 1 != s_frames || !s_projKnown) {
        p.late.clear();
        return;
    }
    u32 saved[7];
    std::memcpy(saved, s_xfProj, sizeof saved);
    for (const LateBatch& k : p.late) {
        std::memcpy(s_xfProj, k.proj, sizeof saved);
        sendProjection();
        meshes(k.b);
    }
    std::memcpy(s_xfProj, saved, sizeof saved);
    sendProjection();
    p.late.clear();
}
void hullWindow(bool open) {
    if (open) {
        s_hullOpen = true;
        s_hullBuild.clear();
        return;
    }
    if (!s_hullOpen) return;
    s_hullOpen = false;
    noteSceneLight();
    if (s_hullBuild.empty()) return;  // (a pass with nothing opaque: the last capture stays)
    s_hull.tri.swap(s_hullBuild);
    s_hull.serial++;
}

// Our own draws (weather particles, the space batch, the skybox faces) load their own picture into texture map 0
// straight to Aurora: the map's glow mask (GX_AURORA_SET_GLOW, gfx/glow.cpp) stays on it otherwise, and the last
// glow-masked game texture there (Home One's hull) lit their quads with its windows (thread "Fix bugs" 2026-12-05:
// window-shaped dots round the sun and over the space dust). Clears it; the game's next texture sends its own again.
void clearGlow(u8 map) {
    if (s_tex[map].glowSent == glow::Bind{}) return;
    s_tex[map].glowSent = glow::Bind{};
    aur(GX_AURORA_SET_GLOW);
    fifo::write_u8(map);
    fifo::write_u32(0);
    fifo::write_f32(0.f);
    fifo::write_f32(0.f);
    fifo::write_f32(0.f);
}

void particles(const ParticleBatch& b) {
    const u32 corners = u32(b.rgba.size());
    if (!corners || b.xyz.size() != size_t(corners) * 3 || b.st.size() != size_t(corners) * 2 || !s_projKnown ||
        s_xfProj[6] != 0)
        return;
    const auto cp = [](u8 reg, u32 v) {
        fifo::write_u8(0x08);
        fifo::write_u8(reg);
        fifo::write_u32(v);
    };
    const auto xf = [](u32 a, const u32* v, u32 n) {
        fifo::write_u8(0x10);
        fifo::write_u32(((n - 1) << 16) | a);
        for (u32 i = 0; i < n; i++) fifo::write_u32(v[i]);
    };
    const auto xf1 = [&](u32 a, u32 v) { xf(a, &v, 1); };
    static constexpr u8 kCp[] = {0x30, 0x50, 0x60, 0x70, 0x80, 0x90};
    static constexpr u16 kXf[] = {0x1008, 0x1009, 0x100E, 0x1010, 0x1012, 0x1018, 0x103F, 0x1040, 0x1050};
    static constexpr u8 kBp[] = {0x00, 0x10, 0x28, 0x30, 0x31, 0x40, 0x41, 0x80, 0x84, 0x88, 0xC0, 0xC1, 0xF3, 0xF6, 0xF7};
    static const u32 atlasId = newTextureId(), deckId = newTextureId(), cirrusId = newTextureId();
    const bool clouds = b.texture == 1 || b.texture == 2;
    const bool own = b.texture == 3;
    if (own && (!b.pic || !b.picSize || b.pic->size() < size_t(b.picSize) * b.picSize * 4)) return;
    u32 version = own ? b.picVersion : 1;
    u32 levels = 1;
    const std::vector<u8>& pic = own ? *b.pic : clouds ? deckPicture(b.texture, b.cover, b.softness, b.streaks, version, levels) : particleAtlas();
    const u32 size = own ? b.picSize : clouds ? u32(kDeckSize) : 128;
    if (s_bpMask != 0xFFFFFF) bpFull(0xFEFFFFFF);
    cp(0x30, 60u << 6);    // position matrix 0, texture matrix identity
    cp(0x50, 0x2200);      // position and colour 0 direct
    cp(0x60, 0x1);         // texture coordinate 0 direct
    cp(0x70, 0x41216009);  // format 0: XYZ f32, RGBA8, ST f32
    cp(0x80, 0x80000000);
    cp(0x90, 0);
    xf1(0x1008, 0x11);  // one colour and one texture coordinate in
    xf1(0x1009, 1);
    xf1(0x100E, 0x1);  // colour 0 and alpha 0: the vertex's, no lighting
    xf1(0x1010, 0x1);
    xf1(0x1012, 0);
    xf1(0x1018, 60u << 6);
    xf1(0x103F, 1);
    xf1(0x1040, 0x280);  // from TEX0, as it is
    xf1(0x1050, 0x3D);   // no post-transform
    static constexpr u32 kIdentity[12] = {0x3F800000, 0, 0, 0, 0, 0x3F800000, 0, 0, 0, 0, 0x3F800000, 0};
    xf(0x0000, kIdentity, 12);
    bpFull(0x00000011);  // one texture coordinate, one colour, one TEV stage, no culling
    bpFull(0x10000000);  // no indirect texture
    bpFull(0x28000000 | (s_bp[0x28] & 0xFFFC00) | 0x40);  // stage 0: map 0, coordinate 0, colour 0
    bpFull(0x30000000 | (size - 1));
    bpFull(0x31000000 | (size - 1));
    bpFull(0x40000007);  // depth: less or equal, not written
    bpFull(0x41000000 | (s_bp[0x41] & 0x10) | 0x8 | 0x1 | (4u << 8) | ((b.additive ? 1u : 5u) << 5));  // blend: source alpha (additive: x 1 added)
    bpFull(0xC008F8AF);  // colour = texture x vertex
    bpFull(0xC108F2F0);  // alpha = texture x vertex
    bpFull(0xF33F0000);  // alpha test: always
    bpFull(0xF6000000 | (s_bp[0xF6] & 0xFFFFF0) | 0x4);  // swap table 0: r g b a
    bpFull(0xF7000000 | (s_bp[0xF7] & 0xFFFFF0) | 0xE);
    // linear; the clouds repeat, mipmapped (linear between levels) with 4x anisotropy so the far sheet doesn't break up
    // into lines at a low angle (2026-12-09); the particle cells clamp, one level
    bpFull(clouds ? (0x80000015 | (6u << 5) | (2u << 19)) : 0x80000090);
    bpFull(0x84000000 | ((levels - 1) * 16) << 8);
    bpFull(0x88000000 | (6u << 20) | ((size - 1) << 10) | (size - 1));
    clearGlow(0);
    aur(GX_AURORA_LOAD_TEXOBJ);
    fifo::write_u8(0);
    fifo::write_u64(reinterpret_cast<u64>(pic.data()));
    fifo::write_u32(size);
    fifo::write_u32(size);
    fifo::write_u32(6);  // RGBA8
    fifo::write_u32(0);
    fifo::write_u8(levels > 1 ? 1 : 0);
    fifo::write_u32(own ? b.picId : b.texture == 1 ? deckId : b.texture == 2 ? cirrusId : atlasId);
    fifo::write_u32(version);
    static u64 lightFrame = ~0ull;
    if (s_hull.serial == s_hullLightSerial && lightFrame != s_frames) noteSceneLight();  // (no craft drawn: the light now)
    s_hullLightSerial = s_hull.serial, lightFrame = s_frames;
    // The cloud sheets (deck, cirrus: 2026-12-11) take neither the point lights nor the light measured at the
    // craft: the point lights were added per quad (at its middle), so the cirrus' big cells overhead showed as flat
    // patches with hard straight edges (only in play: the engines and bolts are point lights), and the craft's light
    // as it changed turned the whole deck from white to dark grey and back. They take the level's light alone.
    const bool lit = !clouds && s_frameLightsFrame == s_frames && s_frameLightCount > 0;
    // the level's light as asked for, times the game's own as measured at the craft (never brighter than plain day)
    float light[3];
    for (int c = 0; c < 3; c++)
        light[c] = 1.f + (b.light[c] * (clouds ? 1.f : std::clamp(s_sceneLight[c], 0.35f, 1.f)) - 1.f) * b.lit;
    constexpr u32 kChunk = 4 * 4000;
    for (u32 first = 0; first < corners; first += kChunk) {
        const u32 n = std::min(kChunk, corners - first);
        fifo::write_u8(0x80);  // quads, format 0
        fifo::write_u16(u16(n));
        for (u32 q = first; q < first + n; q += 4) {
            // the frame's point lights at the quad's middle (laser bolts lighting the rain)
            float add[3] = {0, 0, 0};
            if (lit) {
                float mid[3] = {0, 0, 0};
                for (u32 k = 0; k < 4; k++)
                    for (int c = 0; c < 3; c++) mid[c] += b.xyz[(q + k) * 3 + c] * 0.25f;
                for (u32 i = 0; i < s_frameLightCount; i++) {
                    const FrameLight& l = s_frameLights[i];
                    const float dx = mid[0] - l.pos[0], dy = mid[1] - l.pos[1], dz = mid[2] - l.pos[2];
                    const float d = std::sqrt(dx * dx + dy * dy + dz * dz);
                    const float den = l.k[0] + l.k[1] * d + l.k[2] * d * d;
                    const float att = den > 0.f ? std::min(1.f, 1.f / den) : 0.f;
                    for (int c = 0; c < 3; c++) add[c] += l.rgb[c] * att;
                }
                for (int c = 0; c < 3; c++) add[c] = std::min(add[c], 0.6f);
            }
            for (u32 i = q; i < q + 4; i++) {
                u32 col = scaleColour(b.rgba[i], light);
                if (add[0] + add[1] + add[2] > 0.004f) {
                    u32 out = 0;
                    for (int c = 0; c < 3; c++) {
                        const u32 sh = 24 - 8 * c;
                        out |= u32(std::min(255.f, float((col >> sh) & 0xFF) + add[c] * 255.f)) << sh;
                    }
                    const float lift = std::min(0.3f, (add[0] + add[1] + add[2]) / 3.f);
                    out |= u32(std::min(255.f, float(col & 0xFF) * (1.f + lift)));
                    col = out;
                }
                fifo::write_u32(asBits(b.xyz[i * 3]));
                fifo::write_u32(asBits(b.xyz[i * 3 + 1]));
                fifo::write_u32(asBits(b.xyz[i * 3 + 2]));
                fifo::write_u32(col);
                fifo::write_u32(asBits(b.st[i * 2]));
                fifo::write_u32(asBits(b.st[i * 2 + 1]));
            }
        }
        fifo::finish_draw();
    }
    for (u8 reg : kCp)
        if (s_cpValid[reg]) cp(reg, s_cp[reg]);
    for (u16 a : kXf) xf1(a, s_xfMem[a]);
    xf(0x0000, s_xfMem, 12);
    for (u8 reg : kBp)
        if (s_bpValid[reg]) bpFull((u32(reg) << 24) | (s_bp[reg] & 0xFFFFFF));
    if (s_bpMask != 0xFFFFFF) bpFull(0xFE000000u | s_bpMask);
    s_tex[0].dirty = true;  // (map 0 is sent again before the game's next draw)
}

// --- resident meshes (ResidentMesh, Aurora patch 0047) --------------------------------------------------------------
// What Aurora holds, by key. Only the bridge's own commands touch it (meshes, endFrame: one at a time, in stream order).
struct ResidentHeld {
    std::shared_ptr<const ResidentMesh> mesh;
    u64 lastFrame = 0;
};
std::unordered_map<u32, ResidentHeld> s_resident;
// freed meshes: their data kept a few frames (Aurora reads a mesh it had no room for from it until the free is handled)
std::vector<std::pair<u64, std::shared_ptr<const ResidentMesh>>> s_residentRetired;
u64 s_residentVtxBytes = 0, s_residentIdxBytes = 0;
std::atomic<bool> s_residentFreeAll{false};
std::atomic<u32> s_residentNextKey{1};
// (under Aurora's 32 / 8 MiB regions: room for their alignment and gaps; past it the longest not drawn goes first)
constexpr u64 kResidentVtxBudget = 28ull << 20, kResidentIdxBudget = 7ull << 20;
constexpr u64 kResidentIdleFrames = 3600;  // not drawn for this many frames (~30 s at 120 fps): freed
u64 residentVtxBytes(const ResidentMesh& m) { return (u64(m.vtx.size()) + 15) & ~15ull; }
u64 residentIdxBytes(const ResidentMesh& m) { return (u64(m.idx.size()) * 2 + 3) & ~3ull; }
void residentFree(u32 key) {
    const auto it = s_resident.find(key);
    if (it == s_resident.end()) return;
    aur(GX_AURORA_RESIDENT_FREE);
    fifo::write_u32(key);
    s_residentVtxBytes -= residentVtxBytes(*it->second.mesh);
    s_residentIdxBytes -= residentIdxBytes(*it->second.mesh);
    s_residentRetired.emplace_back(s_frames, std::move(it->second.mesh));
    s_resident.erase(it);
}
// m held by Aurora from here on: uploaded when it is not yet (first freeing the longest not drawn when over the budget;
// with no room even then Aurora draws it from its data each frame)
void residentHold(const std::shared_ptr<const ResidentMesh>& m) {
    if (const auto it = s_resident.find(m->key); it != s_resident.end()) {
        it->second.lastFrame = s_frames;
        return;
    }
    const u64 v = residentVtxBytes(*m), i = residentIdxBytes(*m);
    while (!s_resident.empty() && (s_residentVtxBytes + v > kResidentVtxBudget || s_residentIdxBytes + i > kResidentIdxBudget)) {
        u32 oldest = 0;
        u64 at = s_frames;
        for (const auto& [k, h] : s_resident)
            if (h.lastFrame < at) at = h.lastFrame, oldest = k;
        if (!oldest) break;  // (every one drawn this frame)
        residentFree(oldest);
    }
    aur(GX_AURORA_RESIDENT_MESH);
    fifo::write_u32(m->key);
    fifo::write_u64(reinterpret_cast<u64>(m->vtx.data()));
    fifo::write_u32(u32(m->vtx.size()));
    fifo::write_u32(m->vtxCount);
    fifo::write_u64(reinterpret_cast<u64>(m->idx.data()));
    fifo::write_u32(u32(m->idx.size()));
    s_resident[m->key] = {m, s_frames};
    s_residentVtxBytes += v, s_residentIdxBytes += i;
}
// endFrame: residentFreeAll's request; every 64 frames the meshes nothing else holds any more (a model read again) and
// those not drawn for kResidentIdleFrames
void residentFrameEnd() {
    const bool all = s_residentFreeAll.exchange(false);
    if (all || (s_frames & 63) == 0) {
        std::vector<u32> go;
        for (const auto& [k, h] : s_resident)
            if (all || h.mesh.use_count() == 1 || s_frames - h.lastFrame > kResidentIdleFrames) go.push_back(k);
        for (const u32 k : go) residentFree(k);
        if (all && !go.empty()) logf("gfx", "resident meshes: %zu freed (a new level)", go.size());
    }
    std::erase_if(s_residentRetired, [](const auto& r) { return s_frames - r.first > 8; });
}

// Custom models (weapon_models.cpp): textured triangles, depth tested and written, not blended. The vertices in the batch
// (camera space): the colour per vertex (its shading worked out on the game thread) x the level's light as measured at
// the craft. Its resident draws: the same colour worked out here, by GX's lighting (light 0: the sun, far away) and two
// TEV stages (the light clamped as the per-vertex colour is, then x the texture). Effect models (b.fx 1 alpha blended, 2
// added on top): depth not written, the colour as it is. Every register changed is sent again from the shadows afterwards
// (as particles).
void meshes(const MeshBatch& b) {
    const u32 verts = u32(b.rgba.size());
    const bool stream = verts && verts % 3 == 0 && b.xyz.size() == size_t(verts) * 3 && b.st.size() == size_t(verts) * 2;
    if ((!stream && b.resident.empty()) || !b.tex || b.texW == 0 || b.texH == 0 || b.tex->size() < size_t(b.texW) * b.texH * 4 ||
        !s_projKnown || (s_xfProj[6] != 0 && !b.anyView))
        return;
    const auto cp = [](u8 reg, u32 v) {
        fifo::write_u8(0x08);
        fifo::write_u8(reg);
        fifo::write_u32(v);
    };
    const auto xf = [](u32 a, const u32* v, u32 n) {
        fifo::write_u8(0x10);
        fifo::write_u32(((n - 1) << 16) | a);
        for (u32 i = 0; i < n; i++) fifo::write_u32(v[i]);
    };
    const auto xf1 = [&](u32 a, u32 v) { xf(a, &v, 1); };
    static constexpr u8 kCp[] = {0x30, 0x50, 0x60, 0x70, 0x80, 0x90};
    static constexpr u16 kXf[] = {0x1008, 0x1009, 0x100C, 0x100E, 0x1010, 0x1012, 0x1018, 0x103F, 0x1040, 0x1050};
    static constexpr u8 kBp[] = {0x00, 0x10, 0x11, 0x28, 0x30, 0x31, 0x40, 0x41, 0x80, 0x84, 0x88, 0xC0, 0xC1, 0xC2, 0xC3, 0xF3, 0xF6, 0xF7};
    // the vertex format: position, (normal,) colour 0 and texture coordinate 0, all direct, f32 (colour RGBA8)
    const auto format = [&](bool nrm) {
        cp(0x50, nrm ? 0x2A00 : 0x2200);
        cp(0x70, nrm ? 0x41217009 : 0x41216009);
        xf1(0x1008, nrm ? 0x15 : 0x11);  // one colour, (one normal,) one texture coordinate in
    };
    // the mesh's own normals (view space, as the positions: the normal matrix identity), solid draws only
    const bool nrm = stream && !b.fx && b.nrm.size() == size_t(verts) * 3;
    bool anyNrm = nrm;
    if (s_bpMask != 0xFFFFFF) bpFull(0xFEFFFFFF);
    cp(0x30, 60u << 6);                       // position matrix 0, texture matrix identity
    cp(0x60, 0x1);                            // texture coordinate 0 direct
    cp(0x80, 0x80000000);
    cp(0x90, 0);
    format(nrm);
    xf1(0x1009, 1);
    xf1(0x100E, 0x1);  // colour 0 and alpha 0: the vertex's, no lighting
    xf1(0x1010, 0x1);
    xf1(0x1012, 0);
    xf1(0x1018, 60u << 6);
    xf1(0x103F, 1);
    xf1(0x1040, 0x280);  // from TEX0, as it is
    xf1(0x1050, 0x3D);   // no post-transform
    static constexpr u32 kIdentity[12] = {0x3F800000, 0, 0, 0, 0, 0x3F800000, 0, 0, 0, 0, 0x3F800000, 0};
    xf(0x0000, kIdentity, 12);
    static constexpr u32 kNrmIdentity[9] = {0x3F800000, 0, 0, 0, 0x3F800000, 0, 0, 0, 0x3F800000};
    if (nrm) xf(0x0400, kNrmIdentity, 9);  // (normal matrix 0)
    bpFull(0x00000011);  // one texture coordinate, one colour, one TEV stage, no culling (both sides drawn)
    bpFull(0x10000000);  // no indirect texture
    bpFull(0x28000000 | (s_bp[0x28] & 0xFFFC00) | 0x40);  // stage 0: map 0, coordinate 0, colour 0
    bpFull(0x30000000 | (b.texW - 1));
    bpFull(0x31000000 | (b.texH - 1));
    if (b.fx == 3) {  // depth only (wireframe.cpp's hidden faces): depth written, colour and alpha not
        bpFull(0x40000017);
        bpFull(0x41000000);
    } else if (b.fx) {  // (Rebel Strike's material blend modes, 7F3C9C00: 1 source alpha / 1 - source alpha, 2 source alpha x 1)
        bpFull(0x40000007);  // depth: less or equal, not written
        bpFull(0x41000000 | (s_bp[0x41] & 0x10) | 0x8 | 0x1 | (4u << 8) | ((b.fx == 2 ? 1u : 5u) << 5));
    } else {
        bpFull(0x40000017);  // depth: less or equal, written
        bpFull(0x41000000 | (s_bp[0x41] & 0x10) | 0x8);  // no blend: colour written
    }
    if (b.noDepth) bpFull(0x40000000);  // (no depth test, nothing written)
    if (b.fx == 2) addedFog(true);
    bpFull(0xC008F8AF);  // colour = texture x vertex
    bpFull(0xC108F2F0);  // alpha = texture x vertex
    bpFull(b.alphaRef && !b.fx ? (0xF33C0000u | b.alphaRef) : 0xF33F0000u);  // alpha test: greater than the ref (cut-out) / always
    bpFull(0xF6000000 | (s_bp[0xF6] & 0xFFFFF0) | 0x4);  // swap table 0: r g b a
    bpFull(0xF7000000 | (s_bp[0xF7] & 0xFFFFF0) | 0xE);
    // linear, repeat both ways; with mip levels linear between them, 4x anisotropic (a model's texture sparkles from afar
    // without: BUGS-AND-FIXES 2.37)
    const u32 levels = std::clamp(b.texLevels, 1u, 16u);
    bpFull(levels > 1 ? (0x80000015 | (6u << 5) | (2u << 19)) : 0x80000095);
    bpFull(0x84000000 | ((levels - 1) * 16) << 8);
    bpFull(0x88000000 | (6u << 20) | ((b.texH - 1) << 10) | (b.texW - 1));
    if (b.glowMask && !b.fx) {  // (a custom model's emission: its mask on map 0, the game's next texture sends its own)
        const glow::Bind gb{b.glowMask, b.glow[0], b.glow[1], b.glow[2]};
        if (!(s_tex[0].glowSent == gb)) {
            s_tex[0].glowSent = gb;
            aur(GX_AURORA_SET_GLOW);
            fifo::write_u8(0);
            fifo::write_u32(gb.mask);
            fifo::write_f32(gb.r);
            fifo::write_f32(gb.g);
            fifo::write_f32(gb.b);
        }
    } else {
        clearGlow(0);
    }
    aur(GX_AURORA_LOAD_TEXOBJ);
    fifo::write_u8(0);
    fifo::write_u64(reinterpret_cast<u64>(b.tex->data()));
    fifo::write_u32(b.texW);
    fifo::write_u32(b.texH);
    fifo::write_u32(6);  // RGBA8
    fifo::write_u32(0);
    fifo::write_u8(levels > 1 ? 1 : 0);
    fifo::write_u32(b.texId);
    fifo::write_u32(1);
    float light[3];
    for (int c = 0; c < 3; c++) light[c] = b.levelLight ? 1.f : std::clamp(s_sceneLight[c], 0.35f, 1.f);
    // lit per vertex (b.lit): ambient 0.45 + sun 0.6 x how much the vertex faces it, x the scene light, each part
    // through the level's light filter (a custom level's env.light, as the game's own models get it; identity: as
    // before). The ambient part takes 0.6 of the sun filter at least (the game's shiny models' ambient-only channel
    // goes through the sun filter too: a dark side never goes black)
    float amb[3], sun[3];
    {
        const bool filt = !lightIdentity();
        for (int c = 0; c < 3; c++) {
            const float fs = filt ? s_light.sun[c] : 1.f, fa = filt ? std::max(s_light.amb[c], 0.6f * fs) : 1.f;
            amb[c] = 0.45f * light[c] * fa, sun[c] = 0.6f * light[c] * fs;
        }
    }
    const bool perVertex = stream && !b.fx && !b.fullBright && b.lit.size() == size_t(verts) * 3;
    constexpr u32 kChunk = 3 * 5000;
    for (u32 first = 0; stream && first < verts; first += kChunk) {
        const u32 n = std::min(kChunk, verts - first);
        fifo::write_u8(0x90);  // triangles, format 0
        fifo::write_u16(u16(n));
        for (u32 i = first; i < first + n; i++) {
            fifo::write_u32(asBits(b.xyz[i * 3]));
            fifo::write_u32(asBits(b.xyz[i * 3 + 1]));
            fifo::write_u32(asBits(b.xyz[i * 3 + 2]));
            if (nrm)
                for (u32 c = 0; c < 3; c++) fifo::write_u32(asBits(b.nrm[i * 3 + c]));
            u32 col = b.fx || b.fullBright ? b.rgba[i] : scaleColour(b.rgba[i], light);
            if (perVertex && b.lit[i * 3] >= 0.f) {
                const float d = b.lit[i * 3], e = b.lit[i * 3 + 1], k = b.lit[i * 3 + 2];
                float f[3];
                for (int c = 0; c < 3; c++) f[c] = std::min((amb[c] + sun[c] * d) * k, 1.25f) * (1.f - e) + e;
                col = scaleColour(b.rgba[i], f);
            }
            fifo::write_u32(col);
            fifo::write_u32(asBits(b.st[i * 2]));
            fifo::write_u32(asBits(b.st[i * 2 + 1]));
        }
        fifo::finish_draw();
    }
    // the resident draws: each its own matrices; colour 0 = material x clamp(ambient + light 0 x d) (d: how much the
    // normal faces the sun), worked out so that stage 0's clamp(2 x colour 0) is the per-vertex colour above (the
    // light capped at 1.25, the colour at 1) and stage 1 multiplies it by the texture. Effect models: the material
    // register as it is, one stage
    if (!b.resident.empty()) {
        const auto rgba8 = [](float r, float g, float bl, float a) {
            const auto q = [](float v) { return u32(std::clamp(v * 255.f + 0.5f, 0.f, 255.f)); };
            return (q(r) << 24) | (q(g) << 16) | (q(bl) << 8) | q(a);
        };
        if (b.fx) {
            xf1(0x100E, 0x400);  // colour 0 and alpha 0: the material register, no lighting
            xf1(0x1010, 0x400);
        } else {
            bpFull(0x00000411);  // two TEV stages
            bpFull(0x11000000);  // (stage 1: no indirect texture)
            bpFull(0x28000000 | 0x40 | (0x40u << 12));  // stages 0 and 1: map 0, coordinate 0, colour 0
            bpFull(0xC018FFFA);  // stage 0 colour: clamp(2 x colour 0)
            bpFull(0xC108FFD0);  // stage 0 alpha: alpha 0
            bpFull(0xC208F80F);  // stage 1 colour: texture x stage 0
            bpFull(0xC308F070);  // stage 1 alpha: texture x stage 0
        }
        float sunAt[3] = {0, 0, 0};
        int fmtNrm = -1;
        for (const ResidentDraw& d : b.resident) {
            const ResidentMesh& m = *d.mesh;
            if (!m.vtxCount || m.idx.empty()) continue;
            residentHold(d.mesh);
            if (int(m.nrm) != fmtNrm) format(m.nrm), fmtNrm = int(m.nrm);
            u32 mtx[12];
            for (int i = 0; i < 12; i++) mtx[i] = asBits(d.mtx[i]);
            xf(0x0000, mtx, 12);
            if (m.nrm) {
                u32 nm[9];
                for (int i = 0; i < 9; i++) nm[i] = asBits(d.nrmMtx[i]);
                xf(0x0400, nm, 9);
                anyNrm = true;
            }
            const float* p = d.colour;
            if (b.fx || d.kind == 2) {
                xf1(0x100C, rgba8(p[0], p[1], p[2], p[3]));
            } else if (d.kind == 1) {  // vertex colours x the part's colour x brightness x the light (full bright: not)
                xf1(0x100E, 0x403);   // colour 0 and alpha 0: the vertex's x the ambient register (no lights)
                xf1(0x1010, 0x403);
                float a[3];
                for (int c = 0; c < 3; c++) a[c] = p[c] * d.brightness * (b.fullBright ? 1.f : light[c]) * 0.5f;
                xf1(0x100A, rgba8(a[0], a[1], a[2], p[3]));
            } else {  // lit: (amb + sun x d) x k x (1 - e) + e over 1.25 (the cap), material x 0.625 (x 2 in stage 0)
                xf1(0x100E, 0x506);  // colour 0: the material register, lit by light 0 (clamped diffuse, no falloff)
                xf1(0x1010, 0x0);    // alpha 0: the material register's
                const float k = d.brightness, e = d.emissive;
                float a[3], l[3];
                for (int c = 0; c < 3; c++) {
                    const float am = b.fullBright ? 0.45f : amb[c], su = b.fullBright ? 0.6f : sun[c];
                    a[c] = (am * k * (1.f - e) + e) / 1.25f;
                    l[c] = su * k * (1.f - e) / 1.25f;
                }
                xf1(0x100A, rgba8(a[0], a[1], a[2], 1.f));
                xf1(0x100C, rgba8(p[0] * 0.625f, p[1] * 0.625f, p[2] * 0.625f, p[3]));
                xf1(0x0603, rgba8(l[0], l[1], l[2], 1.f));
                if (d.sun[0] != sunAt[0] || d.sun[1] != sunAt[1] || d.sun[2] != sunAt[2]) {
                    std::copy(d.sun, d.sun + 3, sunAt);
                    const u32 pos[3] = {asBits(d.sun[0] * 1e10f), asBits(d.sun[1] * 1e10f), asBits(d.sun[2] * 1e10f)};
                    xf(0x060A, pos, 3);  // (far away: the same direction at every vertex)
                }
            }
            aur(GX_AURORA_DRAW_RESIDENT);
            fifo::write_u8(0x90);  // triangles, format 0
            fifo::write_u32(m.key);
            fifo::finish_draw();
        }
    }
    for (u8 reg : kCp)
        if (s_cpValid[reg]) cp(reg, s_cp[reg]);
    for (u16 a : kXf) xf1(a, s_xfMem[a]);
    xf(0x0000, s_xfMem, 12);
    if (anyNrm) xf(0x0400, &s_xfMem[0x0400], 9);
    if (!b.resident.empty()) {
        sendXfFiltered(0x100A, 1);  // (the ambient and light 0 through the level's filter, as the game's are sent)
        sendXfFiltered(0x0600, 16);
    }
    for (u8 reg : kBp)
        if (s_bpValid[reg]) bpFull((u32(reg) << 24) | (s_bp[reg] & 0xFFFFFF));
    if (b.fx == 2) addedFog(false);
    if (s_bpMask != 0xFFFFFF) bpFull(0xFE000000u | s_bpMask);
    s_tex[0].dirty = true;  // (map 0 is sent again before the game's next draw)
}

void skyCube(const SkyRequest& r) {
    if (!r.size || !s_projKnown || s_xfProj[6] != 0) return;  // (a perspective view only)
    static bool logged = false;
    if (!logged) {
        logged = true;
        logf("gfx", "skybox cube drawn (faces %u px, distance %g, projection %g %g)", r.size, r.dist, asFloat(s_xfProj[0]),
             asFloat(s_xfProj[2]));
    }
    const auto cp = [](u8 reg, u32 v) {
        fifo::write_u8(0x08);
        fifo::write_u8(reg);
        fifo::write_u32(v);
    };
    const auto xf = [](u32 a, const u32* v, u32 n) {
        fifo::write_u8(0x10);
        fifo::write_u32(((n - 1) << 16) | a);
        for (u32 i = 0; i < n; i++) fifo::write_u32(v[i]);
    };
    const auto xf1 = [&](u32 a, u32 v) { xf(a, &v, 1); };
    // the registers changed, put back below
    static constexpr u8 kCp[] = {0x30, 0x50, 0x60, 0x70, 0x80, 0x90};
    static constexpr u16 kXf[] = {0x1008, 0x1009, 0x100E, 0x1010, 0x1012, 0x1018, 0x103F, 0x1040, 0x1050};
    static constexpr u8 kBp[] = {0x00, 0x10, 0x28, 0x30, 0x31, 0x40, 0x41, 0x80, 0x84, 0x88, 0xC0, 0xC1, 0xF1, 0xF3, 0xF5, 0xF6, 0xF7};
    if (s_bpMask != 0xFFFFFF) bpFull(0xFEFFFFFF);  // (a mask the game has pending would take the next write)

    cp(0x30, 60u << 6);    // position matrix 0, texture matrix identity
    cp(0x50, 0x200);       // position direct
    cp(0x60, 0x1);         // texture coordinate 0 direct
    cp(0x70, 0x41200009);  // format 0: XYZ f32, ST f32
    cp(0x80, 0x80000000);
    cp(0x90, 0);
    xf1(0x1008, 0x10);  // one texture coordinate in
    xf1(0x1009, 0);     // no colors
    xf1(0x1012, 0);     // no second texture matrix
    xf1(0x1018, 60u << 6);
    xf1(0x103F, 1);      // one texture coordinate out
    xf1(0x1040, 0x280);  // from TEX0, as it is
    // and no post-transform (identity, 61): reflection-mapped models (the Hangar's X-wing and A-wing, 2026-12-02)
    // leave their environment matrix (15) here, and the sky came out magnified and turning with the camera
    xf1(0x1050, 0x3D);
    u32 m[12];
    for (u32 row = 0; row < 3; row++)
        for (u32 col = 0; col < 4; col++) m[row * 4 + col] = col < 3 ? asBits(r.rot[row * 3 + col]) : 0;
    xf(0x0000, m, 12);
    u32 vp[6];
    memcpy(vp, s_xfVp, sizeof vp);
    vp[2] = asBits(0.f);
    vp[5] = asBits(16777214.f);
    xf(0x101A, vp, 6);
    bpFull(0x00000001);  // one texture coordinate, no color, one TEV stage, no culling
    bpFull(0x10000000);  // no indirect texture
    bpFull(0x28000000 | (s_bp[0x28] & 0xFFFC00) | 0x3C0);  // stage 0: map 0, coordinate 0
    bpFull(0x30000000 | (r.size - 1));
    bpFull(0x31000000 | (r.size - 1));
    bpFull(0x40000007);  // depth: less or equal, not written
    bpFull(0x41000000 | (s_bp[0x41] & 0x10) | 0x8);  // no blending, color (and alpha as the game has it)
    bpFull(0xC008FFF8);  // the texture's color
    bpFull(0xC108FFC0);  // and alpha
    if (s_tintWindow) sendTintFog();  // a tinted sky (sky.cpp)
    else bpFull(0xF1000000);         // no fog
    bpFull(0xF33F0000);  // alpha test: always
    bpFull(0xF5000000);  // no depth texture
    bpFull(0xF6000000 | (s_bp[0xF6] & 0xFFFFF0) | 0x4);  // swap table 0: r g b a
    bpFull(0xF7000000 | (s_bp[0xF7] & 0xFFFFF0) | 0xE);
    bpFull(0x80000090);  // clamp, linear
    bpFull(0x84000000);
    bpFull(0x88000000 | (6u << 20) | ((r.size - 1) << 10) | (r.size - 1));
    // each face seen from inside: the picture's right, its up, and where it is
    static constexpr float kAxes[6][3][3] = {
        {{0, 0, 1}, {0, 1, 0}, {1, 0, 0}},   {{0, 0, -1}, {0, 1, 0}, {-1, 0, 0}}, {{1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
        {{1, 0, 0}, {0, 0, -1}, {0, -1, 0}}, {{-1, 0, 0}, {0, 1, 0}, {0, 0, 1}},  {{1, 0, 0}, {0, 1, 0}, {0, 0, -1}},
    };
    static constexpr float kCorner[4][2] = {{-1, 1}, {1, 1}, {1, -1}, {-1, -1}};
    clearGlow(0);
    for (u32 f = 0; f < 6; f++) {
        aur(GX_AURORA_LOAD_TEXOBJ);
        fifo::write_u8(0);
        fifo::write_u64(reinterpret_cast<u64>(r.face[f]));
        fifo::write_u32(r.size);
        fifo::write_u32(r.size);
        fifo::write_u32(6);  // RGBA8
        fifo::write_u32(0);
        fifo::write_u8(0);
        fifo::write_u32(r.texId[f]);
        fifo::write_u32(1);
        fifo::write_u8(0x80);  // quads, format 0
        fifo::write_u16(4);
        for (const auto& k : kCorner) {
            for (u32 c = 0; c < 3; c++)
                fifo::write_u32(asBits((kAxes[f][2][c] + kAxes[f][0][c] * k[0] + kAxes[f][1][c] * k[1]) * r.dist));
            fifo::write_u32(asBits((k[0] + 1.f) * 0.5f));
            fifo::write_u32(asBits((1.f - k[1]) * 0.5f));
        }
        fifo::finish_draw();
    }
    if (r.meltAmount > 0.002f) skyHorizonBand(r, cp, xf1);
    for (u8 reg : kCp)
        if (s_cpValid[reg]) cp(reg, s_cp[reg]);
    for (u16 a : kXf) xf1(a, s_xfMem[a]);
    xf(0x0000, s_xfMem, 12);
    xf(0x101A, s_xfVp, 6);
    for (u8 reg : kBp)
        if (s_bpValid[reg]) bpFull((u32(reg) << 24) | (s_bp[reg] & 0xFFFFFF));
    if (s_tintWindow) sendTintFog();  // (the rest of the tinted sky keeps the tint)
    if (s_bpMask != 0xFFFFFF) bpFull(0xFE000000u | s_bpMask);
    s_tex[0].dirty = true;  // (map 0 is sent again before the game's next draw)
}

// Debugging: R2_GX_SKIP=<first>-<last>:<filter>[;...] drops the draws matching <filter> while
// the retrace count is in [first, last] (s<first>-<last>: seconds since the start instead; the
// retrace count runs ahead while a cinematic is skipped, and with the frame rate). Filters: v<VCD low hex> (e.g. v1E00),
// p<primitive hex> (e.g. pB8), t<map 0 image address hex> (BP 0x94 value, e.g. t47F9B),
// b<BP 0x41 blend mode hex>, z<BP 0x40 z mode hex>, i<first>-<last> (draw index within the
// frame, decimal), or * (everything). One rule per window: screenshots taken
// meanwhile show what each group of draws is.
struct SkipRule {
    u64 first, last;
    bool seconds;
    char kind;
    u32 value, value2;
};
std::vector<SkipRule> parseSkipRules() {
    std::vector<SkipRule> rules;
    const char* s = getenv("R2_GX_SKIP");
    while (s && *s) {
        char* end;
        SkipRule r{};
        r.seconds = *s == 's';
        if (r.seconds) s++;
        r.first = strtoull(s, &end, 10);
        r.last = *end == '-' ? strtoull(end + 1, &end, 10) : r.first;
        if (*end != ':') break;
        r.kind = end[1];
        if (r.kind == '*') {
            end += 2;
        } else if (r.kind == 'i') {
            r.value = u32(strtoul(end + 2, &end, 10));
            r.value2 = *end == '-' ? u32(strtoul(end + 1, &end, 10)) : r.value;
        } else {
            r.value = u32(strtoul(end + 2, &end, 16));
        }
        rules.push_back(r);
        logf("gfx", "skip rule: vblanks %llu-%llu drop %c%X", (unsigned long long)r.first, (unsigned long long)r.last,
             r.kind, r.value);
        s = *end == ';' ? end + 1 : end;
    }
    return rules;
}
bool skipDraw(u8 op) {
    static const std::vector<SkipRule> rules = parseSkipRules();
    const u32 draw = s_frameDraws++;
    static u64 announced = ~0ull;
    for (size_t i = 0; i < rules.size(); i++) {
        const SkipRule& r = rules[i];
        static const u64 startTb = tbNow();
        const u64 now = r.seconds ? (tbNow() - startTb) / kTbClock : s_vblanks;
        if (now < r.first || now > r.last) continue;
        if (announced != i) {
            announced = i;
            logf("gfx", "skip rule %zu active (vblank %llu, frame %llu)", i, (unsigned long long)s_vblanks, (unsigned long long)s_frames);
        }
        if (r.kind == '*' || (r.kind == 'v' && s_vcdLo == r.value) || (r.kind == 'p' && (op & 0xF8) == r.value) ||
            (r.kind == 't' && (s_bp[0x94] & 0xFFFFFF) == r.value) || (r.kind == 'i' && draw >= r.value && draw <= r.value2) ||
            (r.kind == 'b' && (s_bp[0x41] & 0xFFFF) == r.value) || (r.kind == 'z' && (s_bp[0x40] & 0x1F) == r.value))
            return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------
// widescreen menu backgrounds
// ---------------------------------------------------------------------------------------
// The menu screens (title, SELECT GAME, Options...) lay a mosaic of panel tiles over the 4:3
// screen: dozens of orthographic CMPR quads, each with its own texture, the textures allocated
// one after another and drawn in that order. In widescreen those quads keep their shape inside
// the 4:3 area (bars at the sides). Tiling fills the sides: each tile is drawn again one 4:3
// width to the left and to the right (the projection's x translation +-2 in NDC; Aurora then
// squeezes it like the original), so the right side continues with the background's left
// edge and the left side with its right edge.
// A run of at least kTileRun such draws with ascending texture addresses marks those textures
// as background tiles; draws using them are tiled from then on (the run's first frame is not).
// Off in missions (setMenuTiling): HUD pieces must never be repeated.
// The mosaic was not made to repeat, so where a copy meets the original the panels break off
// in a hard vertical line. Once the run is drawn (seamBlend, before the next draw that is not
// a tile), a band just outside each seam starts as the mirror image of the original's edge,
// which continues it seamlessly, and fades into the copy (a custom Aurora draw sampling a
// snapshot of the EFB).
constexpr u32 kTileRun = 8;
bool s_menuTiling = false;
bool s_cardWindow = false;  // inside a front-end ship card's draw (kMenuCardMagic): never a tile
struct TileTex {
    u64 lastFrame;
};
std::unordered_map<u64, TileTex> s_tileTex;  // texture (address | format/size << 32)
std::vector<u64> s_tileRun;                   // current run of ascending candidate textures
u32 s_tileRunLast = 0;
bool s_tileRunOk = false;    // the current run reached kTileRun: its later tiles join at once
bool s_seamPending = false;  // tiles were copied since the last seam blend

// how many copies each side needs to reach the screen's edge (0: not wider than 4:3)
int tileCopies() {
    const settings::Settings& st = settings::get();
    float a = settings::aspectValue(st.aspect);
    if (a <= 0.f) {
        u32 w = 0, h = 0;
        AuroraGetRenderSize(&w, &h);
        a = h ? float(w) / float(h) : 4.f / 3.f;
    }
    const float k = a / (4.f / 3.f);
    if (k < 1.01f) return 0;
    return int((k - 1.f) / 2.f) + 1;  // copy n covers up to 2n + 1 widths
}

// a candidate: orthographic, textured from map 0 with a CMPR texture of tile size
bool tileCandidate(u64& key) {
    if (!s_projKnown || s_xfProj[6] == 0) return false;
    if ((s_vcdHi & 3) == 0 || (s_bp[0x00] & 0xF) == 0) return false;  // no texture coordinates / texgens
    const u32 img = s_bp[0x88];
    if (((img >> 20) & 0xF) != 0xE) return false;  // CMPR
    const u32 w = (img & 0x3FF) + 1, h = ((img >> 10) & 0x3FF) + 1;
    if (w < 16 || h < 16 || w > 512 || h > 512) return false;
    const u32 addr = (s_bp[0x94] & 0xFFFFFF) << 5;
    key = u64(addr) | (u64(img & 0xFFFFFF) << 32);
    return true;
}

// the draw at p (already sent once): its copies at the sides
void tileDraw(const u8* p, u32 len) {
    if (!s_menuTiling) return;
    u64 key;
    if (!tileCandidate(key)) return;
    if (s_cardWindow) {
        // a ship card's piece: not a tile, and the run of the mosaic around it goes on as if it wasn't there
        const u32 addr = u32(key);
        static int logs = 0;
        if (s_tileTex.erase(key) && logs < 20) {
            logs++;
            logf("gfx", "menu card texture %08X was taken for a background tile: dropped", addr);
        } else if (s_tileRunOk && addr > s_tileRunLast && addr - s_tileRunLast <= 0x10000 && logs < 20) {
            logs++;  // (what it did before the card window: joined the mosaic's run and was repeated)
            logf("gfx", "menu card texture %08X follows the background tiles (%08X): kept out of the run", addr,
                 s_tileRunLast);
        }
        return;
    }
    const u32 addr = u32(key);
    // run detection: ascending addresses, a few KiB apart (the same texture again continues it)
    if (s_tileRun.empty() || addr != s_tileRunLast) {
        const bool continues = !s_tileRun.empty() && addr > s_tileRunLast && addr - s_tileRunLast <= 0x10000;
        if (!continues) {
            s_tileRun.clear();
            s_tileRunOk = false;
        }
        if (s_tileRunOk) {
            s_tileTex[key] = {s_frames};
        } else {
            s_tileRun.push_back(key);
            if (s_tileRun.size() >= kTileRun) {
                for (u64 k : s_tileRun) s_tileTex[k] = {s_frames};
                s_tileRunOk = true;
            }
        }
    }
    s_tileRunLast = addr;
    auto it = s_tileTex.find(key);
    if (it == s_tileTex.end()) return;
    it->second.lastFrame = s_frames;
    const int n = tileCopies();
    if (!n) return;
    for (int i = 1; i <= n; i++)
        for (const float side : {2.f, -2.f}) {
            sendProjection(side * float(i));
            fifo::write_data(p, len);
            fifo::finish_draw();
        }
    sendProjection();
    s_seamPending = true;
}

// is the draw about to be sent one of the known background tiles?
bool isTileDraw() {
    u64 key;
    return s_menuTiling && !s_cardWindow && tileCandidate(key) && s_tileTex.count(key);
}

// --- seam blend ---------------------------------------------------------------------------
// Runs on Aurora's render worker inside the EFB pass: one band outside each seam, as wide as
// kSeamBand of the target's height. The seams are where the 4:3 picture and each copy end: the
// logical frame (640x480) maps to the target's full height, so they sit (2j + 1) * 2/3 of the
// height either side of the center for copy j (two copies a side past 36:9). Each pixel mixes
// the mirror image across the seam (continues the picture inside it) into what is there (the
// copy outside) along a smoothstep. Shaders run per pixel even with MSAA; the snapshot is
// resolved.
constexpr float kSeamBand = 0.08f;
aurora::gfx::DrawTypeId s_seamType = aurora::gfx::InvalidDrawType;

struct SeamPayload {
    WGPUTextureView snapshot;  // a reference of its own, released by the draw
    float band;
    u32 copies;  // per side
};

const char* const kSeamShader = R"(
@group(0) @binding(0) var snap: texture_2d<f32>;
struct Band { band: f32, copies: f32 };
@group(0) @binding(1) var<uniform> u: Band;

struct VOut { @builtin(position) pos: vec4<f32>, @location(0) @interpolate(flat) seam: f32 };

// the mirror axis of seam j (0 = the 4:3 picture's edge) on the right (else the left): moved in
// by two logical pixels (the outermost texels carry the tiles' edge filtering, a bright line
// the mirror would double)
fn seamX(dim: vec2<f32>, j: u32, right: bool) -> f32 {
    let d = dim.y * (2.0 / 3.0) * f32(2u * j + 1u) - dim.y / 240.0;
    return dim.x * 0.5 + select(-d, d, right);
}

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VOut {
    let dim = vec2<f32>(textureDimensions(snap));
    let b = vi / 6u;  // band: seam b / 2, right side when odd
    let right = (b & 1u) == 1u;
    let x0 = seamX(dim, b / 2u, right);
    let x1 = x0 + select(-1.0, 1.0, right) * dim.y * u.band;
    let c = vi % 6u;
    let fu = select(0.0, 1.0, c == 1u || c == 4u || c == 5u);
    let fv = select(0.0, 1.0, c == 2u || c == 3u || c == 5u);
    let px = mix(x0, x1, fu);
    var o: VOut;
    o.pos = vec4<f32>(px / dim.x * 2.0 - 1.0, 1.0 - fv * 2.0, 0.0, 1.0);
    o.seam = x0;
    return o;
}

@fragment
fn fs_main(@builtin(position) p: vec4<f32>, @location(0) @interpolate(flat) seam: f32) -> @location(0) vec4<f32> {
    let dimi = vec2<i32>(textureDimensions(snap));
    let dim = vec2<f32>(dimi);
    let t = smoothstep(0.0, 1.0, abs(p.x - seam) / (dim.y * u.band));
    let y = clamp(i32(p.y), 0, dimi.y - 1);
    let mx = clamp(i32(2.0 * seam - p.x), 0, dimi.x - 1);
    let a = textureLoad(snap, vec2<i32>(mx, y), 0);
    let b = textureLoad(snap, vec2<i32>(clamp(i32(p.x), 0, dimi.x - 1), y), 0);
    return mix(a, b, t);
}
)";

void seamDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload,
              size_t size, void*) {
    if (size != sizeof(SeamPayload)) return;
    SeamPayload sp;
    memcpy(&sp, payload, sizeof sp);
    const wgpu::TextureView snapshot = wgpu::TextureView::Acquire(sp.snapshot);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount || !snapshot) return;
    // one pipeline per render target layout (render worker thread only)
    struct Pipe {
        wgpu::RenderPipeline pipeline;
        wgpu::BindGroupLayout bgl;
        wgpu::Buffer uniform;
        float band = -1.f;
        u32 copies = 0;
    };
    static std::unordered_map<u64, Pipe> pipes;
    Pipe& pp = pipes[layout.key];
    if (!pp.pipeline) {
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kSeamShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "menu seams"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        const wgpu::BindGroupLayoutEntry entries[2] = {
            {.binding = 0,
             .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat,
                         .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 1,
             .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = 16}},
        };
        const wgpu::BindGroupLayoutDescriptor bd{.label = "menu seams", .entryCount = 2, .entries = entries};
        pp.bgl = ctx.device.CreateBindGroupLayout(&bd);
        const wgpu::PipelineLayoutDescriptor pld{.label = "menu seams", .bindGroupLayoutCount = 1,
                                                 .bindGroupLayouts = &pp.bgl};
        const wgpu::PipelineLayout pl = ctx.device.CreatePipelineLayout(&pld);
        std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
        for (u32 i = 0; i < layout.colorAttachmentCount; i++)
            targets[i] = {.format = layout.colorAttachments[i].format,
                          .writeMask = i == aurora::gfx::SceneColorAttachmentIndex ? wgpu::ColorWriteMask::All
                                                                                   : wgpu::ColorWriteMask::None};
        const wgpu::FragmentState fs{
            .module = module, .entryPoint = "fs_main", .targetCount = layout.colorAttachmentCount, .targets = targets.data()};
        const wgpu::DepthStencilState ds{.format = layout.depthStencilFormat,
                                         .depthWriteEnabled = false,
                                         .depthCompare = wgpu::CompareFunction::Always};
        const wgpu::RenderPipelineDescriptor rd{
            .label = "menu seams",
            .layout = pl,
            .vertex = {.module = module, .entryPoint = "vs_main"},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList},
            .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
            .multisample = {.count = layout.sampleCount},
            .fragment = &fs,
        };
        pp.pipeline = ctx.device.CreateRenderPipeline(&rd);
        const wgpu::BufferDescriptor ubd{.label = "menu seams",
                                         .usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst,
                                         .size = 16};
        pp.uniform = ctx.device.CreateBuffer(&ubd);
    }
    if (pp.band != sp.band || pp.copies != sp.copies) {
        const float u[4] = {sp.band, float(sp.copies), 0.f, 0.f};
        ctx.queue.WriteBuffer(pp.uniform, 0, u, sizeof u);
        pp.band = sp.band, pp.copies = sp.copies;
    }
    const wgpu::BindGroupEntry bge[2] = {{.binding = 0, .textureView = snapshot},
                                         {.binding = 1, .buffer = pp.uniform, .size = 16}};
    const wgpu::BindGroupDescriptor bgd{.label = "menu seams", .layout = pp.bgl, .entryCount = 2, .entries = bge};
    const wgpu::BindGroup bg = ctx.device.CreateBindGroup(&bgd);
    const u32 w = layout.colorAttachments[0].width, h = layout.colorAttachments[0].height;
    pass.SetPipeline(pp.pipeline);
    pass.SetBindGroup(0, bg);
    pass.SetViewport(0.f, 0.f, float(w), float(h), 0.f, 1.f);
    pass.SetScissorRect(0, 0, w, h);
    pass.Draw(12 * sp.copies);
}

// After a run of tiles (and their copies): blend the seams on what is in the EFB now.
void seamBlend() {
    s_seamPending = false;
    if (aurora::gfx::is_offscreen()) return;
    if (s_seamType == aurora::gfx::InvalidDrawType)
        s_seamType = aurora::gfx::register_draw_type({.label = "menu seams", .draw = seamDraw});
    static const float band = [] {
        const char* e = getenv("R2_SEAM_BAND");  // tuning: fraction of the height (0 = off)
        return e ? float(atof(e)) : kSeamBand;
    }();
    const int copies = tileCopies();
    if (band <= 0.f || copies <= 0) return;
    aurora::gfx::ResolvedTargets out;
    if (!aurora::gfx::resolve_pass({.color = true}, out) || !out.color) return;
    SeamPayload sp{out.color.Get(), band, u32(copies)};
    wgpuTextureViewAddRef(sp.snapshot);
    if (!aurora::gfx::push_custom_draw(s_seamType, &sp, sizeof sp)) wgpuTextureViewRelease(sp.snapshot);
}

// --- SELECT GAME's X-wing -----------------------------------------------------------------
// SELECT GAME shows an X-wing from behind (or below) as three orthographic CMPR sprites: the
// upper and the lower wing (560x160, rotated by their position matrices) and then the fuselage
// (224x256), right of the menu with both wings reaching left. In widescreen the picture goes
// on right of the fuselage, where the other two wings belong: each wing is drawn again,
// mirrored about the fuselage's center line (projection x scale negated, culling swapped for
// the flipped winding), so it moves and turns with the original. The fuselage comes after
// the wings, so the axis is the wing's center plus the offset to the fuselage measured before
// (the sprites move together).
bool s_wingSeen = false;  // this frame
float s_wingCenter = 0.f;
bool s_wingOffsetKnown = false;
float s_wingOffset = 0.f;  // fuselage center - wing center (NDC)

// The draw's horizontal extent in (4:3) NDC: its positions through the current position
// matrix and projection. Plain formats only: no per-vertex matrix index.
bool drawExtentX(const u8* p, u32 len, float& minX, float& maxX) {
    const u32 fmt = p[0] & 7, count = be16(p + 1);
    if (!count || !s_projKnown || (s_vcdLo & 1)) return false;
    const u32 vs = (len - 3) / count;
    const u32 A = s_vatA[fmt];
    const u32 posType = (s_vcdLo >> 9) & 3, compType = (A >> 1) & 7, comps = (A & 1) ? 3 : 2;
    const u32 cs = compSize(compType);
    if (!posType || !cs) return false;
    const float scale = 1.f / float(1u << ((A >> 4) & 0x1F));
    const u32 off = u32(__builtin_popcount((s_vcdLo >> 1) & 0xFF));  // texture matrix indices
    const float* m = &s_xfMtx[(s_cpMtxA & 0x3F) * 4];
    const float p0 = asFloat(s_xfProj[0]), p1 = asFloat(s_xfProj[1]);
    minX = 1e30f;
    maxX = -1e30f;
    for (u32 i = 0; i < count; i++) {
        const u8* d = p + 3 + i * vs + off;
        if (posType >= 2) {
            const u32 idx = posType == 2 ? d[0] : be16(d);
            d = physPtr(s_arrays[0].base + idx * s_arrays[0].stride, comps * cs);
            if (!d) return false;
        }
        float v[3] = {0.f, 0.f, 0.f};
        for (u32 c = 0; c < comps; c++) {
            const u8* q = d + c * cs;
            switch (compType) {
            case 0: v[c] = float(q[0]) * scale; break;
            case 1: v[c] = float(s8(q[0])) * scale; break;
            case 2: v[c] = float(be16(q)) * scale; break;
            case 3: v[c] = float(s16(be16(q))) * scale; break;
            default: v[c] = asFloat(be32(q)); break;
            }
        }
        const float ex = m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3];
        float x;
        if (s_xfProj[6]) {
            x = p0 * ex + p1;
        } else {
            const float ez = m[8] * v[0] + m[9] * v[1] + m[10] * v[2] + m[11];
            if (ez >= 0.f) return false;
            x = (p0 * ex + p1 * ez) / -ez;
        }
        minX = std::min(minX, x);
        maxX = std::max(maxX, x);
    }
    return true;
}

// the draw at p (already sent once): a wing gets its mirror image
void xwingDraw(const u8* p, u32 len) {
    if (!s_menuTiling || !s_projKnown || s_xfProj[6] == 0) return;
    const u32 img = s_bp[0x88];
    if (((img >> 20) & 0xF) != 0xE) return;  // CMPR
    const u32 w = (img & 0x3FF) + 1, h = ((img >> 10) & 0x3FF) + 1;
    const bool wing = w == 560 && h == 160, body = w == 224 && h == 256;
    if (!wing && !body) return;
    float x0, x1;
    if (!drawExtentX(p, len, x0, x1)) return;
    const float c = (x0 + x1) * 0.5f;
    if (body) {
        if (s_wingSeen) {
            s_wingOffset = c - s_wingCenter;
            s_wingOffsetKnown = true;
        }
        return;
    }
    s_wingSeen = true;
    s_wingCenter = c;
    if (!s_wingOffsetKnown || !tileCopies()) return;
    const u32 gen = s_bp[0x00] & 0xFFFFFF, cull = (gen >> 14) & 3;
    const bool swap = cull == 1 || cull == 2;
    if (swap) bpFull((gen & ~(3u << 14)) | ((3 - cull) << 14));
    sendProjection(0.f, true, c + s_wingOffset);
    fifo::write_data(p, len);
    fifo::finish_draw();
    sendProjection();
    if (swap) bpFull(gen);
}

// --- full-frame cards in widened views ------------------------------------------------------
// The crawl's "A long time ago..." card is one perspective quad (640x384 CMPR: blue text on
// black, clamped) placed to fill the cinematic's own 2.105:1 view edge to edge. Widescreen opens
// that view, and on displays wider than 2.105 (21:9, 32:9) the starfield drawn before it showed
// past its sides; on displays below about 3:2 (windows) the view opens taller and it showed above
// and below. Such a quad (four vertices covering the game's view, direct f32 positions, no indexed
// attributes) gets four extensions drawn after it: from each edge outward, every vertex carrying
// that edge's attributes (texture coordinates: the clamped edge column or row, the card's
// border). They do not overlap the card, so a fading card blends the same everywhere; where the
// view does not reach past the card they lie off-screen.
void cardFill(const u8* p, u32 len) {
    if (p[0] != 0x80 || be16(p + 1) != 4 || !s_projKnown || s_xfProj[6] != 0) return;  // one perspective quad
    const u32 lo = s_vcdLo, hi = s_vcdHi, fmt = p[0] & 7, A = s_vatA[fmt];
    if (lo & 0x1FF) return;                    // per-vertex matrix indices
    if (((lo >> 9) & 3) != 1 || ((A >> 1) & 7) != 4 || !(A & 1)) return;  // direct f32 xyz positions
    for (u32 sh = 11; sh <= 15; sh += 2)
        if (((lo >> sh) & 3) > 1) return;     // indexed normals / colors
    for (u32 t = 0; t < 8; t++)
        if (((hi >> (2 * t)) & 3) > 1) return;  // indexed texture coordinates
    const u32 vs = (len - 3) / 4;
    if (vs < 12) return;
    const float* m = &s_xfMtx[(s_cpMtxA & 0x3F) * 4];
    const float p0 = asFloat(s_xfProj[0]), p1 = asFloat(s_xfProj[1]), p2 = asFloat(s_xfProj[2]),
                p3 = asFloat(s_xfProj[3]);
    float pos[4][3], nx[4], ny[4];
    for (u32 i = 0; i < 4; i++) {
        const u8* d = p + 3 + i * vs;  // positions come first (no matrix indices)
        for (u32 c = 0; c < 3; c++) pos[i][c] = asFloat(be32(d + 4 * c));
        const float* v = pos[i];
        const float ex = m[0] * v[0] + m[1] * v[1] + m[2] * v[2] + m[3];
        const float ey = m[4] * v[0] + m[5] * v[1] + m[6] * v[2] + m[7];
        const float ez = m[8] * v[0] + m[9] * v[1] + m[10] * v[2] + m[11];
        if (ez >= 0.f) return;
        nx[i] = (p0 * ex + p1 * ez) / -ez;
        ny[i] = (p2 * ey + p3 * ez) / -ez;
    }
    const float minX = std::min({nx[0], nx[1], nx[2], nx[3]}), maxX = std::max({nx[0], nx[1], nx[2], nx[3]});
    const float minY = std::min({ny[0], ny[1], ny[2], ny[3]}), maxY = std::max({ny[0], ny[1], ny[2], ny[3]});
    if (minX > -0.98f || maxX < 0.98f || minY > -0.98f || maxY < 0.98f) return;  // not the whole view
    // a screen-aligned rectangle: two vertices on each side edge, two on the top and bottom
    const float tolX = 0.02f * (maxX - minX), tolY = 0.02f * (maxY - minY);
    bool left[4], top[4];
    for (u32 i = 0; i < 4; i++) {
        left[i] = nx[i] - minX < tolX;
        if (!left[i] && maxX - nx[i] >= tolX) return;
        top[i] = maxY - ny[i] < tolY;
        if (!top[i] && ny[i] - minY >= tolY) return;
    }
    u32 corners = 0;  // one vertex at each
    for (u32 i = 0; i < 4; i++) corners |= 1u << (left[i] * 2 + top[i]);
    if (corners != 15) return;
    // the vertex on the other side edge in the same row (h), on the other of top and bottom in
    // the same column (v)
    u32 partner[2][4] = {};
    for (u32 i = 0; i < 4; i++)
        for (u32 j = 0; j < 4; j++) {
            if (left[j] != left[i] && top[j] == top[i]) partner[0][i] = j;
            if (top[j] != top[i] && left[j] == left[i]) partner[1][i] = j;
        }
    constexpr float kOut = 4.f;  // how far out (card sizes): past a 32:9 screen's sides
    static std::vector<u8> buf;
    buf.assign(p, p + len);
    for (int side = 0; side < 4; side++) {  // left, right, top, bottom extensions
        const bool* edge = side < 2 ? left : top;
        const u32* other = partner[side / 2];
        for (u32 i = 0; i < 4; i++) {
            const bool onSide = edge[i] == (side % 2 == 0);
            const u32 src = onSide ? i : other[i];  // that edge's vertex in this row / column
            u8* d = buf.data() + 3 + i * vs;
            memcpy(d, p + 3 + src * vs, vs);
            if (onSide) {  // moved outward, away from the opposite edge
                const u32 o = other[i];
                for (u32 c = 0; c < 3; c++) {
                    const u32 w = asBits(pos[i][c] + (pos[i][c] - pos[o][c]) * kOut);
                    d[4 * c] = u8(w >> 24); d[4 * c + 1] = u8(w >> 16); d[4 * c + 2] = u8(w >> 8); d[4 * c + 3] = u8(w);
                }
            }
        }
        fifo::write_data(buf.data(), len);
        fifo::finish_draw();
    }
}

void tileFrameEnd() {
    s_tileRun.clear();
    s_tileRunLast = 0;
    s_tileRunOk = false;
    s_seamPending = false;
    s_wingSeen = false;
    // a screen's tiles stop being drawn: forget them (the memory may hold other textures later)
    if (s_frames % 64 == 0)
        for (auto it = s_tileTex.begin(); it != s_tileTex.end();)
            it = s_frames - it->second.lastFrame > 120 ? s_tileTex.erase(it) : std::next(it);
}
}  // namespace

// the display's refresh rate, exact where SDL knows it (119.88 Hz), 0 if unknown
double displayRefresh() {
    SDL_Window* w = aurora_get_window();
    const SDL_DisplayMode* m = w ? SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(w)) : nullptr;
    if (!m) return 0.0;
    if (m->refresh_rate_numerator > 0 && m->refresh_rate_denominator > 0)
        return double(m->refresh_rate_numerator) / double(m->refresh_rate_denominator);
    return m->refresh_rate > 0 ? double(m->refresh_rate) : 0.0;
}

int displayRefreshHz() { return int(displayRefresh() + 0.5); }

// The GPU's largest 2D texture side (Aurora asks Dawn for the adapter's best limits): the frame
// buffer must fit in it (menu.cpp caps the internal resolution's scale). WebGPU's guaranteed 8192
// until the device exists.
unsigned maxTextureSize() {
    static unsigned cached = 0;
    if (!cached && aurora::webgpu::g_device) {
        wgpu::Limits limits{};
        aurora::webgpu::g_device.GetLimits(&limits);
        cached = limits.maxTextureDimension2D;
    }
    return cached ? cached : 8192;
}

// The emulated retrace rate. With V-Sync on, a frame waits for the display's refresh: at 144 on
// a 120 Hz display the game thread waited for Aurora's presents, so the game ran 111-120 frames a
// second and its sound clock fell up to 28% short. So with V-Sync the retrace follows the
// display: its refresh when the setting is at or above it, else a whole fraction of it within
// 1 Hz of the setting (60 on a 120 Hz display: exactly 60.00, no frame shown three times now and
// then), else the setting. The game paces itself by real time, so any rate keeps its speed.
double retraceHz() {
    // R2_FPS=<30-2000> or max (2000; benches, tools\bench.ps1 -Uncapped): the retrace rate past the menu's choices,
    // V-Sync's display rate ignored. Environment only (never saved). The game's frame time is real time above 60 Hz
    // (hle_game.cpp frameDelta, down to 0.25 ms), so it keeps its speed.
    static const double s_envFps = [] {
        const char* e = getenv("R2_FPS");
        if (!e || !*e) return 0.0;
        const double v = std::strcmp(e, "max") == 0 ? 2000.0 : atof(e);
        return v >= 30.0 ? std::min(v, 2000.0) : 0.0;
    }();
    if (s_envFps > 0) return s_envFps;
    const settings::Settings& s = settings::get();
    const double set = s.fps == 60 ? 60000.0 / 1001.0 : double(s.fps);
    const double r = s.vsync ? displayRefresh() : 0.0;
    if (r < 30.0) return set;
    if (set >= r - 1.0) return r;
    for (int k = 2; k <= 4; k++)
        if (std::abs(r / k - set) < 1.0) return r / k;
    return set;
}

u32 newTextureId() { return s_nextTexId++; }
u32 skyQueue(const SkyRequest& r) {
    const u32 n = s_skyNext++ & 63;
    s_skyQueue[n] = r;
    return n;
}
const Hull& playerHull() { return s_hull; }
const Hull& pickHull() { return s_pick; }
u64 pickHullFrame() { return s_pickFrame; }
// Our own ground (terrain.h, terrain_draw.cpp): at its marker, the sun's colour (the level's sun, light 7, through
// the level's light filter; the last one seen when light 7 holds something else now), a steady ambient through the
// filter (the game's ambient register changes from draw to draw, which made the ground blink), then the custom draw
// with Aurora's GX state brought up to here.
TerrainFrame s_terrainQueue[8];
u32 s_terrainNext = 0;
float s_terrainSun[3] = {0.8f, 0.8f, 0.8f};
void terrainMarker(const TerrainFrame& f) {
    if (!s_projKnown || s_xfProj[6] != 0) return;  // (a perspective view only)
    const auto ch = [](u32 rgba, int c) { return float((rgba >> (24 - 8 * c)) & 0xFF) / 255.f; };
    const u32 sun7 = 0x600 + 7 * 16;
    if (isSunLight(sun7 + 3) && (s_xfMem[sun7 + 3] & 0xFFFFFF00u) != 0)
        for (int c = 0; c < 3; c++) s_terrainSun[c] = ch(s_xfMem[sun7 + 3], c);
    // the ambient: the level's own (its sun record +8, terrain.cpp) or a steady default, through the level's light
    // filter (the sun record's ambient went to the ground unfiltered: a night filter left the ground lit)
    constexpr float kAmbient[3] = {0.42f, 0.42f, 0.46f};
    float amb[3], sun[3];
    for (int c = 0; c < 3; c++) {
        amb[c] = std::min(1.f, (f.hasAmbientColor ? f.ambientColor[c] : kAmbient[c]) * s_light.amb[c]);
        sun[c] = std::min(1.f, s_terrainSun[c] * s_light.sun[c]);
    }
    fifo::drain();  // (Aurora's GX state up to this point in the stream)
    terrainDraw(f, amb, sun);
}
// The shader planet (terrain.h PlanetFrame, planet_draw.cpp): in the ground's place over the cloud layer, lit as the
// ground is (light 7 here is the last model's, so the ground's last sun colour)
PlanetFrame s_planetQueue[8];
u32 s_planetNext = 0;
void planetMarker(const PlanetFrame& f) {
    if (!s_projKnown || s_xfProj[6] != 0) return;  // (a perspective view only)
    constexpr float kAmbient[3] = {0.42f, 0.42f, 0.46f};
    float amb[3], sun[3];
    for (int c = 0; c < 3; c++) {
        amb[c] = std::min(1.f, (f.hasAmbientColor ? f.ambientColor[c] : kAmbient[c]) * s_light.amb[c]);
        sun[c] = std::min(1.f, s_terrainSun[c] * s_light.sun[c]);
    }
    fifo::drain();
    planetDraw(f, amb, sun);
}

// The lighting engine (lighting.h, gfx/lighting_draw.cpp): at its marker the sun's colour (as the ground's: light 7
// through the level's light filter), the game's glow lights of this frame (s_frameLights: explosions, laser glow; view
// space), then the pass. A game light on a laser bolt gives the bolt its colour (the game's own red, green or ion blue)
// and is not added twice; the others become point lights.
LightingFrame s_lightingQueue[8];
u32 s_lightingNext = 0;
void lightingMarker(LightingFrame& f) {
    if (!s_projKnown || s_xfProj[6] != 0) return;  // (a perspective view only)
    // the sun's colour: the ground's marker took it (light 7 after the game's ground setup); here light 7 holds whatever
    // the last model loaded
    // the scene's ambient as the ground takes it (terrainMarker): the GX ambient register at this point holds whatever
    // the last model drew with, so shadows went darker and lighter from frame to frame
    constexpr float kAmbient[3] = {0.42f, 0.42f, 0.46f};
    float sun[3], amb[3];
    for (int c = 0; c < 3; c++) {
        sun[c] = s_terrainSun[c] * s_light.sun[c];
        amb[c] = std::min(1.f, kAmbient[c] * s_light.amb[c]);
    }
    if (s_frameLightsFrame == s_frames) {
        const size_t bolts = f.lights.size();
        for (u32 i = 0; i < s_frameLightCount; i++) {
            const FrameLight& g = s_frameLights[i];
            float rgb[3] = {g.rgb[0], g.rgb[1], g.rgb[2]};
            const float top = std::max({rgb[0], rgb[1], rgb[2]});
            if (!(top > 0.02f)) continue;
            // a light riding on the camera is no light in the world: one sits 1050 straight above it (view x and z ~0,
            // white): lit per pixel it washed the whole ground, on in some passes and off in others; another sits 1 in
            // front of it (view 0 0 -1, white, radius 25: 2026-12-11, a white-hot patch on any hull near the camera)
            const float camD2 = g.pos[0] * g.pos[0] + g.pos[1] * g.pos[1] + g.pos[2] * g.pos[2];
            if ((std::abs(g.pos[0]) < 1.f && std::abs(g.pos[2]) < 1.f) || camD2 < 2.f * 2.f) continue;
            // on a bolt (within 60 of its streak): that bolt's colour
            bool used = false;
            for (size_t b = 0; b < bolts && !used; b++) {
                FrameLight2& l = f.lights[b];
                if (!l.line) continue;  // (laser bolts only: engine glows are points)
                float ab[3], ap[3];
                for (int c = 0; c < 3; c++) ab[c] = l.b[c] - l.a[c], ap[c] = g.pos[c] - l.a[c];
                const float len2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
                const float t = len2 > 1e-4f ? std::clamp((ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / len2, 0.f, 1.f) : 0.f;
                float d2 = 0;
                for (int c = 0; c < 3; c++) {
                    const float d = ap[c] - ab[c] * t;
                    d2 += d * d;
                }
                if (d2 > 60.f * 60.f) continue;
                if (l.kind != 3)
                    for (int c = 0; c < 3; c++) l.rgb[c] = rgb[c] / top;
                l.kind = 3;
                used = true;
            }
            if (used) continue;
            // a point light: as far as the game's falloff 1 / (k0 + k1 d + k2 d^2) stays above 1/25
            FrameLight2 l;
            for (int c = 0; c < 3; c++) l.a[c] = g.pos[c], l.rgb[c] = rgb[c] / top;
            const float k0 = g.k[0], k1 = g.k[1], k2 = g.k[2];
            float r = 300.f;
            if (k2 > 1e-9f) r = (-k1 + std::sqrt(std::max(0.f, k1 * k1 - 4.f * k2 * (k0 - 25.f)))) / (2.f * k2);
            else if (k1 > 1e-9f) r = (25.f - k0) / k1;
            l.radius = std::clamp(std::isfinite(r) ? r : 300.f, 20.f, 1500.f);
            l.intensity = 1.5f * top;
            l.line = false;
            l.kind = 3;
            f.lights.push_back(l);
        }
    }
    fifo::drain();  // (Aurora's GX state up to this point in the stream)
    if (lightingDraw(f, sun, amb, s_shadowCasters)) s_lightingFrame = s_frames;
    fogVolumeDraw();  // the volumetric fog (gfx/fog_volume.h): after the light pass, before the weather and effects
    s_bigCasterR = s_passBigR;
    s_skyDraws = s_passSkyDraws;
    for (int c = 0; c < 3; c++) s_bigCaster[c] = s_passBig[c];
    s_shadowCasters.clear();
    s_shadowHold = true;
}
u32 shadowSkyDraws() { return s_skyDraws; }
void shadowBiggestCaster(float& radius, float mid[3]) {
    radius = s_bigCasterR;
    for (int c = 0; c < 3; c++) mid[c] = s_bigCaster[c];
}
u32 lightingQueue(LightingFrame&& f) {
    const u32 n = s_lightingNext++ & 7;
    s_lightingQueue[n] = std::move(f);
    return n;
}

bool secondView() { return s_secondView && s_secondViewPass; }

u32 terrainQueue(TerrainFrame&& f) {
    const u32 n = s_terrainNext++ & 7;
    s_terrainQueue[n] = std::move(f);
    return n;
}
u32 planetQueue(PlanetFrame&& f) {
    const u32 n = s_planetNext++ & 7;
    s_planetQueue[n] = std::move(f);
    return n;
}
u32 particleQueue(ParticleBatch&& b) {
    const u32 n = s_particleNext++ & 15;
    s_particleQueue[n] = std::move(b);
    return n;
}
u32 instanceQueue(const std::vector<float>& matrices) {
    const u32 n = s_instanceNext++ & 255;
    s_instanceQueue[n] = matrices;
    return n;
}
u32 wireQueue(const WireStyle& st) {
    const u32 n = s_wireNext++ & 255;
    s_wireQueue[n] = st;
    return n;
}
u32 scorchQueue(ScorchSet&& s) {
    const u32 n = s_scorchNext++ & 255;
    s_scorchQueue[n] = std::move(s);
    return n;
}
std::vector<HullSnap> hullSnapAnswers() {
    std::lock_guard lk(s_snapMu);
    return std::exchange(s_snapAnswers, {});
}
u32 meshQueue(MeshBatch&& b) {
    const u32 n = s_meshNext++ & 255;
    std::swap(s_meshQueue[n], b);
    return n;
}
u32 newResidentKey() {
    u32 k = s_residentNextKey.fetch_add(1);
    if (k == 0) k = s_residentNextKey.fetch_add(1);  // (0: Aurora's "every mesh")
    return k;
}
void residentFreeAll() { s_residentFreeAll.store(true); }
u32 lightQueue(const float sun[3], const float ambient[3]) {
    const u32 n = s_lightNext++ & 15;
    for (int c = 0; c < 3; c++) s_lightQueue[n].sun[c] = sun[c], s_lightQueue[n].amb[c] = ambient[c];
    return n;
}
u32 skyTintQueue(u8 r, u8 g, u8 b, float amount) {
    const u32 n = s_tintNext++ & 15;
    s_tintQueue[n] = {(u32(r) << 16) | (u32(g) << 8) | b, amount};
    return n;
}

void setMenuTiling(bool on) {
    if (on == s_menuTiling) return;
    workerDrain();  // (its draws read these)
    s_menuTiling = on;
    s_tileTex.clear();
    s_tileRun.clear();
    s_tileRunOk = false;
    s_seamPending = false;
    s_wingOffsetKnown = false;
}

namespace {

void onCommand(const u8* p, u32 len) {
    ensureFrame();
    if (s_dumpAtTb && tbNow() >= s_dumpAtTb && !s_dump) [[unlikely]] {
        s_dumpAtTb = 0;
        if (!s_dumpTimes.empty()) {
            s_dumpAtTb = s_dumpTimes.front();
            s_dumpTimes.erase(s_dumpTimes.begin());
        }
        s_dumpFrame = s_frames + 1;
    }
    if (s_frames >= s_dumpFrame && s_frames < s_dumpFrame + s_dumpCount) [[unlikely]] {
        if (!s_dump) {
            char name[64];
            snprintf(name, sizeof name, "build/gx_frame_%llu.txt", (unsigned long long)s_frames);
            std::error_code ec;
            std::filesystem::create_directories("build", ec);  // (started from another folder: made there)
            s_dump = fopen(name, "w");
            logf("gfx", "dumping frame %llu to %s", (unsigned long long)s_frames,
                 (std::filesystem::current_path(ec) / name).string().c_str());
        }
        if (s_dump && s_frames != s_dumpLast) {
            // the frame's starting state: every BP register and the vertex arrays
            fprintf(s_dump, "=== presented frame %llu\nBP state:", (unsigned long long)s_frames);
            for (int r = 0; r < 256; r++) fprintf(s_dump, "%s%02X=%06X", r % 16 ? " " : "\n  ", r, s_bp[r] & 0xFFFFFF);
            fprintf(s_dump, "\nCP arrays:");
            for (int r = 0; r < 16; r++) fprintf(s_dump, " %d:%08X/%u", r, s_arrays[r].base, s_arrays[r].stride);
            fputc('\n', s_dump);
            s_dumpLast = s_frames;
        }
        if (s_dump) dumpCommand(p, len);
    } else if (s_dump) {
        for (const auto& l : s_dumpLoads) {
            fprintf(s_dump, "LATER %08X:", l.addr);
            if (const u8* d = physPtr(l.addr, l.words * 4))
                for (u32 i = 0; i < l.words; i++) fprintf(s_dump, " %08X", be32(d + 4 * i));
            fputc('\n', s_dump);
        }
        s_dumpLoads.clear();
        fclose(s_dump);
        s_dump = nullptr;
        s_dumpFrame = ~0ull;
        logf("gfx", "frames dumped to build/gx_frame_*.txt");
    }
    const u8 op = p[0];
    if (op >= 0x80 && op < 0xC0) {
        // skipping a cinematic (hle_game.cpp): the game runs flat out and nothing is drawn
        if (cinematicSkip()) return;
        if (s_secondView && !s_secondViewPass) return;  // (the second view had no pass)
        if (skipDraw(op)) [[unlikely]]
            return;
        if (s_wireOpen && !s_secondView) {  // a model with a look (model_look.h): kept for its lines, not drawn
            drawTriangles(p, len, s_wireTris, 9 * 60000);
            return;
        }
        if (s_seamPending && !isTileDraw()) seamBlend();  // the background is complete
        screenSpace2D();
        fillScreen();
        prepareArrays(p);
        prepareTextures();
        // Aurora merges consecutive draws with unchanged state. That broke on this game's
        // empty/short strips until Aurora patch 0005; R2_NO_MERGE=1 makes every draw stand alone
        // again (a TLUT load into slot 1023, none, is always handled and dirties the textures).
        static const bool allowMerge = !envFlag("R2_NO_MERGE");
        if (!allowMerge && s_bpMask == 0xFFFFFF) {
            fifo::write_u8(0x61);
            fifo::write_u32(0x650003FFu);
        }
        const bool relit = relightShiny();
        fifo::write_data(p, len);
        fifo::finish_draw();
        if (relit) relightRestore();
        if (!s_secondView && !s_instanceWindow) {
            if (s_hullOpen) hullCapture(p, len);
            if (s_pickOpen) pickCapture(p, len);
            if (s_scorchOpen) scorchCapture(p, len);  // (scorch.h: a model with marks)
            if (!s_noShadowWindow) shadowCapture(p, len);
        }
        tileDraw(p, len);
        xwingDraw(p, len);
        cardFill(p, len);
        return;
    }
    switch (op) {
    case 0x08: {  // CP register
        const u8 reg = p[1];
        const u32 v = be32(p + 2);
        s_cp[reg] = v;
        s_cpValid.set(reg);
        if (reg >= 0xA0 && reg <= 0xAF) {  // array base: sent as a host pointer when used
            Array& a = s_arrays[reg - 0xA0];
            if (a.base != (v & 0x3FFFFFFF)) {
                a.base = v & 0x3FFFFFFF;
                a.sentSize = 0;
            }
            return;
        }
        if (reg >= 0xB0 && reg <= 0xBF) s_arrays[reg - 0xB0].stride = v & 0xFF;
        else if (reg == 0x50) s_vcdLo = v;
        else if (reg == 0x60) s_vcdHi = v;
        else if ((reg & 0xF8) == 0x70) s_vatA[reg & 7] = v;
        else if ((reg & 0xF8) == 0x80) s_vatB[reg & 7] = v;
        else if ((reg & 0xF8) == 0x90) s_vatC[reg & 7] = v;
        else if (reg == 0x30) s_cpMtxA = v;
        fifo::write_data(p, len);
        return;
    }
    case 0x20: case 0x28: case 0x30: case 0x38: {  // indexed XF load from arrays 12-15
        const u32 n = 12 + (op - 0x20) / 8;
        const u32 idx = be16(p + 1), cnt = (be16(p + 3) >> 12) + 1;
        const u32 stride = s_arrays[n].stride ? s_arrays[n].stride : 4;
        const u32 dst = be16(p + 3) & 0xFFF;
        if (const u8* d = physPtr(s_arrays[n].base + idx * stride, cnt * 4)) {
            for (u32 i = 0; i < cnt && dst + i < kXfShadow; i++) {
                const u32 w = be32(d + 4 * i);
                s_xfMem[dst + i] = w;
                if (n == 12 && dst + i < 256) memcpy(&s_xfMtx[dst + i], &w, 4);  // position matrices
            }
            if (dst < kXfShadow) s_xfBlock[dst] = std::max(s_xfBlock[dst], u16(cnt));
        }
        sendArray(n, idx * stride + cnt * 4);
        if (n == 15 && dst < 0x680 && dst + cnt > 0x600) noteLights(dst, cnt);
        if (n == 15 && !lightPassthrough() && dst + cnt <= kXfShadow && xfTouchesLights(dst, cnt)) {
            sendXfFiltered(dst, cnt);  // (lights through the light filter: sent as an immediate load)
            return;
        }
        fifo::write_data(p, len);
        return;
    }
    case 0x61: {  // BP register
        const u32 raw = be32(p + 1);
        const u8 reg = u8(raw >> 24);
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kSecondViewMagic) {
            secondViewWindow(!(raw & 1));  // a second view of the world (ext::frameEnd)
            return;
        }
        if (reg == kScreenSpaceMarker && s_secondView && !s_secondViewPass) return;  // (no pass: none of our draws)
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kScreenSpaceMagic) {
            s_screenSpaceWindow = raw & 1;  // hle_TargetingPass's bracket: not for the GPU (and
            return;                         // a pending BP mask stays for the game's next write)
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kScreenSpaceAllMagic) {
            s_screenSpaceAllWindow = raw & 1;  // hle_ReticleDraw's bracket
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kFillMagic) {
            s_fillWindow = raw & 1;  // hle_CutsceneVideoDraw's bracket
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFC0) == kSkyMagic) {
            if (!cinematicSkip()) skyCube(s_skyQueue[raw & 63]);  // a skybox (skybox_files.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kSpaceLightMagic) {
            // a space-zone model (terrain.cpp): the light colours as the game has them, then back through the filter
            const bool on = !(raw & 1);
            if (on != s_spaceLight && !(s_light == LightFilter{})) {
                s_spaceLight = on;
                for (u32 a = 0x603; a < 0x680; a += 16) sendXfFiltered(a, 1);
                sendXfFiltered(0x100A, 2);
            }
            s_spaceLight = on;
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kMenuCardMagic) {
            s_cardWindow = !(raw & 1);  // lua_menu.cpp's bracket round a menu ship card's draw
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kDepthWriteMagic) {
            zWriteWindow(!(raw & 1));  // trees.cpp's bracket round a custom level's trees
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kSkyDrawMagic) {
            s_skyWindow = !(raw & 1);  // sky::draw's bracket: no shadow casters inside
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kNoShadowMagic) {
            s_noShadowWindow = !(raw & 1);
            return;
        }
        if (reg == kScreenSpaceMarker && ((raw & 0xFFFF00) == kInstanceMagic || (raw & 0xFFFFFF) == kInstanceEnd)) {
            s_instanceWindow = (raw & 0xFFFFFF) != kInstanceEnd;
            const std::vector<float>* m = s_instanceWindow ? &s_instanceQueue[raw & 255] : nullptr;
            aur(GX_AURORA_SET_INSTANCES);
            fifo::write_u32(m ? u32(m->size() / 12) : 0);
            if (m) fifo::write_data(m->data(), u32(m->size() * 4));
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFF0) == kSkyTintMagic) {
            skyTintWindow(true, raw & 15);  // sky::draw's tint bracket
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFF) == kSkyTintEnd) {
            skyTintWindow(false, 0);
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFF0) == kParticleMagic) {
            if (!cinematicSkip()) {  // weather (weather.cpp); the space batch carries the stars
                const ParticleBatch& b = s_particleQueue[raw & 15];
                if (b.stars.on && s_projKnown && s_xfProj[6] == 0) {
                    fifo::drain();  // (Aurora's GX state up to this point in the stream)
                    starsDraw(b.stars);
                }
                particles(b);
            }
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFF00) == kMeshMagic) {
            if (const u32 late = (s_meshNext - 1u - (raw & 255)) & 255; late >= 16) {  // (RS1 crafts check, 2026-12-08)
                static int logged = 0;
                if (logged++ < 3) logf("gfx", "mesh marker %u ran %u batches after it was queued (a display list played later?)", raw & 255, late);
            }
            if (!cinematicSkip()) meshes(s_meshQueue[raw & 255]);  // custom models (weapon_models.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFF8) == kTerrainMagic) {
            if (!cinematicSkip()) terrainMarker(s_terrainQueue[raw & 7]);  // our own ground (terrain.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFF8) == kPlanetMagic) {
            if (!cinematicSkip()) planetMarker(s_planetQueue[raw & 7]);  // the shader planet (terrain.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFF8) == kLightingMagic) {
            if (!cinematicSkip() && !s_secondView) lightingMarker(s_lightingQueue[raw & 7]);  // the lighting engine (lighting.h)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFC) == hyper::kHyperMagic) {
            if (!cinematicSkip() && s_projKnown && s_xfProj[6] == 0) {  // the hyperspace exit (gfx/hyperspace.cpp)
                fifo::drain();  // (Aurora's GX state up to this point in the stream)
                hyper::run(raw & 3);
            }
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFC) == warp::kWarpMagic) {
            if (!cinematicSkip() && s_projKnown && s_xfProj[6] == 0) {  // the effect files' screen warp (gfx/warp.cpp)
                fifo::drain();  // (Aurora's GX state up to this point in the stream)
                const float proj[4] = {asFloat(s_xfProj[0]), asFloat(s_xfProj[1]), asFloat(s_xfProj[2]), asFloat(s_xfProj[3])};
                warp::run(raw & 3, proj);
            }
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFF) == bloom::kBloomMagic) {
            if (!cinematicSkip()) bloom::run();  // the glow masks' bloom (bloom.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFF) == kMovieMagic) {
            if (!cinematicSkip() && !s_secondView) movieMarker();  // the menu's video next (lua_menu.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && ((raw & 0xFFFF00) == kWireMagic || (raw & 0xFFFFFF) == kWireEnd)) {
            wireWindow(raw);  // a model with a look (model_look.h, gfx/wireframe.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && ((raw & 0xFFFF00) == kScorchMagic || (raw & 0xFFFFFF) == kScorchEnd)) {
            scorchWindow(raw);  // a model with scorch marks (scorch.h, gfx/scorch_draw.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kPickHullMagic) {
            if (!s_secondView) pickWindow(!(raw & 1));  // the Ship Editor's ship being drawn (ship_nodes.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kAddedFogMagic) {
            addedFog(!(raw & 1));  // the game's explosion fireballs (hle_game.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFFE) == kHullMagic) {
            if (!s_secondView) hullWindow(!(raw & 1));  // the player's craft being drawn (weather.cpp)
            return;
        }
        if (reg == kScreenSpaceMarker && (raw & 0xFFFFF0) == kLightMagic) {
            setLight(s_lightQueue[raw & 15]);  // environment.cpp's sun / ambient filter
            return;
        }
        if (reg == 0xFE) {
            s_bpMask = raw & 0xFFFFFF;
            fifo::write_data(p, len);
            return;
        }
        const u32 v = (s_bp[reg] & ~s_bpMask) | (raw & s_bpMask & 0xFFFFFF);
        const bool masked = s_bpMask != 0xFFFFFF;
        s_bpMask = 0xFFFFFF;
        s_bp[reg] = v;
        s_bpValid.set(reg);
        if (s_tintWindow && reg >= 0xEE && reg <= 0xF2) {  // the game's fog inside a tinted sky: kept for the window's end
            if (masked) bpFull(0xFEFFFFFF);                  // (Aurora took the mask: clear it)
            return;
        }
        if ((reg >= 0x80 && reg <= 0x9B) || (reg >= 0xA0 && reg <= 0xBB)) {
            const u32 idx = reg & 0x1F;
            if (idx < 0x1C) s_tex[(idx & 3) + (reg >= 0xA0 ? 4 : 0)].dirty = true;
        } else if (reg == 0x59) {
            // Scissor box offset. Hardware: field = (offset + 340) / 2, and both the scissor
            // box and the primitives move by -offset in the EFB. Aurora only moves its scissor,
            // by 2 * a 9-bit signed field (its GXSetScissorBoxOffset writes (offset - 342) / 2),
            // which cannot hold this game's offsets (the bottom-half pass uses 238). So Aurora
            // always gets the fixed bias (-340) and the bridge applies the offset itself: to the
            // scissor box and, through the projection, to the geometry. (The later SDK of the
            // European and Japanese releases biases by 342: sdkBiasExtra.)
            const s32 bias = 340 + sdkBiasExtra();
            const s32 offX = s32(2 * (v & 0x3FF)) - bias, offY = s32(2 * ((v >> 10) & 0x3FF)) - bias;
            if (offX != s_boxOffX || offY != s_boxOffY || !s_boxBiasSent) {
                s_boxOffX = offX;
                s_boxOffY = offY;
                s_boxBiasSent = true;
                const u32 f = (0u - 170u) & 0x3FF;
                bpFull(0x59000000u | (f << 10) | f);
                sendScissor();
                sendProjection();
            }
            return;
        } else if (reg == 0x20 || reg == 0x21) {  // scissor box: moved by the box offset
            sendScissor();
            return;
        } else if (reg == 0x65) {  // TLUT load into TMEM: remember it, bind at draw time
            s_tlutLoads[v & 0x3FF] = {(s_bp[0x64] & 0xFFFFFF) << 5, ((v >> 10) & 0x7FF) * 16};
            return;
        } else if (reg == 0x52) {
            if (s_secondView) return;  // (the second view: the main view's copies stay)
            if (s_seamPending) seamBlend();  // before the copy takes the background
            const bool disp = v & (1u << 14);
            shadowPassEnd();  // (the sun shadows' capture: a new pass starts after a copy)
            // A display copy makes a picture only if it lands in the frame buffer the VI scans
            // out (front or back). The game builds each 640x450 XFB from two 640x226 copies
            // (top and bottom halves rendered in separate EFB passes), and also uses display
            // copies into a scratch buffer just to clear EFB bands: those go to Aurora as
            // texture copies, which keeps the clear without touching the picture.
            const u32 dest = (s_bp[0x4B] & 0xFFFFFF) << 5, stride = (s_bp[0x4D] & 0x3FF) * 32;
            const u32 h = ((s_bp[0x4A] >> 10) & 0x3FF) + 1;
            u32 line = 0, lines = 0;
            const bool shown = disp && viLocateCopy(dest, stride, line, lines);
            // Reaching the bottom completes the frame. So does a second copy to the top (a
            // frame that never reached the bottom was a whole picture after all), which bounds
            // how many game frames can pile into one of Aurora's. Battle of Hoth's intro copies
            // its first 304-line frame while the VI still scans 450 lines (the new VI setup
            // lands at the next retrace), the second into an XFB the VI does not show yet, and
            // only the third completes: ~54,000 draws in one frame (Aurora patch 0018).
            const bool completes = shown && (line + h >= lines || (line == 0 && s_topCopied));
            if (shown && line == 0) s_topCopied = true;
            // level.thumbnail (level_thumb.h): the EFB holds this part of the picture until the copy below
            if (shown) rt::thumb::displayCopy(s_bp[0x49] & 0x3FF, (s_bp[0x49] >> 10) & 0x3FF, (s_bp[0x4A] & 0x3FF) + 1, h, line, lines, completes);
            // and tools (ext::displayCopy) take the frame the same way
            if (shown && rt::ext::displayCopy)
                rt::ext::displayCopy({s_bp[0x49] & 0x3FF, (s_bp[0x49] >> 10) & 0x3FF, (s_bp[0x4A] & 0x3FF) + 1, h, line, lines, completes});
            if (disp && s_copyLog)
                logf("gfx", "display copy src %u,%u %ux%u stride %u -> %08X: %s line %u of %u (%u draws in the frame)", s_bp[0x49] & 0x3FF,
                     (s_bp[0x49] >> 10) & 0x3FF, (s_bp[0x4A] & 0x3FF) + 1, h, stride, dest, shown ? "XFB" : "not in XFB",
                     line, lines, s_frameDraws);
            static const bool presentAtTexCopy = getenv("R2_NO_XFB") && atoi(getenv("R2_NO_XFB")) == 2;
            if (!disp && presentAtTexCopy) {  // debugging: show the EFB as a texture copy sees it
                endFrame();
                ensureFrame();
            }
            if (disp && !shown) {
                const u32 tex = v & ~(1u << 14);
                prepareCopy(tex);
                fifo::write_u8(0x61);
                fifo::write_u32(0x52000000u | tex);
                fifo::publish();
                return;
            }
            if (completes && !s_xfb) {  // present the EFB as it is before the copy clears it
                endFrame();
                ensureFrame();
            }
            if (shown) {
                aur(GX_AURORA_LOAD_DISP_COPY_DST);
                fifo::write_u32(line);
                fifo::write_u32(lines);
            }
            prepareCopy(v);
            fifo::write_data(p, len);
            fifo::publish();
            if (completes && s_xfb) endFrame();  // the XFB is complete
            return;
        }
        if (s_zWriteWindow && (reg == 0x40 || reg == 0xF3)) {  // (a custom level's trees: zWriteWindow)
            bpFull((u32(reg) << 24) | zWriteValue(reg, v));
            return;
        }
        // Debugging: R2_GX_OVERRIDE=nocull,zalways,aalways,nofog relaxes per-draw tests to find
        // what rejects missing geometry.
        static const char* ovr = getenv("R2_GX_OVERRIDE");
        if (ovr && (reg == 0x00 || reg == 0x40 || reg == 0xF3 || reg == 0xF1)) {
            u32 w = v;
            if (reg == 0x00 && strstr(ovr, "nocull") && ((w >> 14) & 3) != 3) w &= ~(3u << 14);  // not CULL_ALL
            if (reg == 0x40 && strstr(ovr, "zalways")) w |= 7u << 1;
            if (reg == 0xF3 && strstr(ovr, "aalways")) w = (w & ~(0xFFu << 16)) | (7u << 16) | (7u << 19);
            if (reg == 0xF1 && strstr(ovr, "nofog")) w &= ~(7u << 21);
            bpFull((u32(reg) << 24) | w);
            return;
        }
        fifo::write_data(p, len);
        // Draw done / draw sync tokens: the game may reuse the memory behind earlier draws once
        // it sees them (Aurora's worker reads arrays and textures when it gets to a draw)
        if ((reg == 0x45 && (v & 2)) || reg == 0x47 || reg == 0x48) gpSync();
        return;
    }
    case 0x10: {  // XF register load: shadow the viewport and projection (scissor box offset)
        const u32 hdr = be32(p + 1);
        const u32 addr = hdr & 0xFFFF, cnt = (len - 5) / 4;
        bool touched = false;
        if (addr < kXfShadow) s_xfBlock[addr] = std::max(s_xfBlock[addr], u16(cnt));  // (the longest: it covers most)
        for (u32 i = 0; i < cnt; i++) {
            const u32 a = addr + i, w = be32(p + 5 + 4 * i);
            if (a < kXfShadow) s_xfMem[a] = w;
            if (a < 0x100) {
                memcpy(&s_xfMtx[a], &w, 4);
            } else if (a >= 0x101A && a <= 0x101F) {
                s_xfVp[a - 0x101A] = w;
                touched = true;
            } else if (a >= 0x1020 && a <= 0x1026) {
                s_xfProj[a - 0x1020] = w;
                s_projKnown = true;
                touched = true;
            }
        }
        if (addr < 0x680 && addr + cnt > 0x600) noteLights(addr, cnt);  // (point lights for the weather particles)
        // The viewport origin (0x101D / 0x101E) in Aurora's 340 convention (sdkBiasExtra; the
        // shadows above keep the game's values, which a save state's replay sends through here)
        const s32 extra = sdkBiasExtra();
        if (extra && addr <= 0x101E && addr + cnt > 0x101D) {
            u8 buf[5 + 4 * 64];
            std::vector<u8> big;
            u8* q = buf;
            if (len > sizeof buf) {
                big.resize(len);
                q = big.data();
            }
            memcpy(q, p, len);
            for (u32 a = std::max<u32>(addr, 0x101D); a <= 0x101E && a < addr + cnt; a++) {
                u8* w = q + 5 + 4 * (a - addr);
                const u32 b = asBits(asFloat(be32(w)) - float(extra));
                w[0] = u8(b >> 24), w[1] = u8(b >> 16), w[2] = u8(b >> 8), w[3] = u8(b);
            }
            fifo::write_data(q, len);
        } else if (!lightPassthrough() && addr + cnt <= kXfShadow && xfTouchesLights(addr, cnt)) {
            sendXfFiltered(addr, cnt);
        } else {
            fifo::write_data(p, len);
        }
        if (touched && (s_boxOffX || s_boxOffY)) sendProjection();
        return;
    }
    case 0x40:  // CALL_DL: inlined by the CP model
        return;
    default:
        fifo::write_data(p, len);
        return;
    }
}

#ifdef _WIN32
void sendToBack(void* hwnd) {
    constexpr unsigned SWP_NOSIZE = 0x1, SWP_NOMOVE = 0x2, SWP_NOACTIVATE = 0x10;
    SetWindowPos(hwnd, reinterpret_cast<void*>(1) /* HWND_BOTTOM */, 0, 0, 0, 0, SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE);
    // Out of the way entirely: left of every monitor and without a taskbar button (a tool
    // window), so a test run cannot be clicked, closed or minimized by someone working at the
    // machine. DWM still renders it, and PrintWindow still captures it. R2_ONSCREEN=1 keeps it
    // visible.
    if (envFlag("R2_ONSCREEN")) return;
    constexpr int GWL_EXSTYLE = -20, SM_XVIRTUALSCREEN = 76, SW_HIDE = 0, SW_SHOWNOACTIVATE = 4;
    constexpr long long WS_EX_TOOLWINDOW = 0x80, WS_EX_APPWINDOW = 0x40000;
    ShowWindow(hwnd, SW_HIDE);  // (the taskbar only drops the button of a hidden window)
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW);
    SetWindowPos(hwnd, reinterpret_cast<void*>(1), GetSystemMetrics(SM_XVIRTUALSCREEN) - 8000, 0, 0, 0,
                 SWP_NOSIZE | SWP_NOACTIVATE);
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);
#else
void sendToBack(void*) {  // (Windows only: test windows out of the way)
#endif
}

void logCallback(AuroraLogLevel level, const char* module, const char* message, unsigned int len) {
    static const char* names[] = {"debug", "info", "warn", "error", "fatal"};
    static const bool debug = envFlag("R2_AURORA_DEBUG");
    if (level == LOG_DEBUG && !debug) return;
    logf("aurora", "%s %s: %.*s", names[level], module, int(len), message);
    if (level == LOG_FATAL) fatal("Aurora: %.*s", int(len), message);
}

// --- the GX worker --------------------------------------------------------------------------
// onCommand for most commands on a thread of its own: the bridge's per-command work (register
// shadows, a draw's arrays and textures, writing Aurora's FIFO) was ~20% of the game thread in
// Battle of Hoth's flight on a Steam Deck, where that thread is the limit. The game thread keeps
// the CP model (gx_fifo.cpp) and copies each command into a ring; the worker takes them in order.
// The rest runs on the game thread once the worker has handled everything before it
// (workerDrain), because it reaches outside the bridge or the game waits on it:
// - the first command of a frame (ensureFrame: Aurora's frame, SDL's events),
// - EFB copies (presentation, the VI, the menu at the end of a frame),
// - draw done and draw sync tokens (the game may reuse the memory behind earlier draws),
// - commands too long for the ring.
// gpSync drains it too (CP reads, save states), as do the few calls into the bridge from outside
// that change what the worker reads (setMenuTiling, save states). Guest memory the worker reads
// (textures, palettes, indexed loads) it reads a little later than the game issued the command, as
// the GPU did; the game waits for the GPU through the points above before reusing it.
// R2_GX_WORKER=0: no worker (every command on the game thread, as before).
constexpr u64 kRingBytes = 16ull << 20;
constexpr u32 kRingWrap = 0xFFFFFFFFu;  // a record's length: the rest of the ring is padding
u8* s_ring = nullptr;
bool s_workerOn = false;
// Each on a cache line of its own: the game thread writes the head for every command, the worker
// the done count for every command (sharing a line, they bounced between the cores each time).
alignas(64) std::atomic<u64> s_ringHead{0};  // bytes the game thread has written (records: u32 length, u32 0, bytes)
alignas(64) std::atomic<u64> s_ringDone{0};  // bytes the worker has handled
alignas(64) std::atomic<bool> s_workerAsleep{false};
alignas(64) u64 s_doneSeen = 0;  // (game thread) the done count as last read: room known without reading it
thread_local bool t_onWorker = false;

inline void cpuRelax() {
#if defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)
    __builtin_ia32_pause();
#elif defined(__aarch64__) || defined(_M_ARM64)
    __asm__ __volatile__("yield");
#endif
}

// Commands as they lie in the stream, one after another
GxSizer s_bridgeSizer;
void bridgeCommands(const u8* p, u32 len) {
    for (u32 pos = 0; pos < len;) {
        const u32 n = u32(s_bridgeSizer.length(p + pos, len - pos));
        if (!n || n > len - pos) [[unlikely]] {  // (the CP model only hands over complete ones)
            logf("gx", "bridge: command %02X does not fit its run", p[pos]);
            return;
        }
        if (p[pos] == 0x08) s_bridgeSizer.cp(p[pos + 1], gxBe32(p + pos + 2));
        if (p[pos] != 0x00 || !s_inFrame) onCommand(p + pos, n);
        pos += n;
    }
}

void workerLoop() {
    t_onWorker = true;
    u64 t = 0;
    for (;;) {
        u64 h = s_ringHead.load(std::memory_order_acquire);
        if (t == h) {
            for (int i = 0; i < 1000 && t == h; i++) {  // (some microseconds before sleeping)
                cpuRelax();
                h = s_ringHead.load(std::memory_order_acquire);
            }
            if (t == h) {
                // The game thread publishes a command with a plain store and wakes the worker if it
                // sees it asleep; a command published as it fell asleep waits for the next one or
                // for workerDrain, which wakes it (nothing needs a command handled before a drain).
                s_workerAsleep.store(true);
                if (s_ringHead.load() == t) s_ringHead.wait(t);
                s_workerAsleep.store(false, std::memory_order_relaxed);
                continue;
            }
        }
        while (t != h) {
            const u64 off = t % kRingBytes;
            u32 len;
            memcpy(&len, s_ring + off, 4);
            if (len == kRingWrap) {
                t += kRingBytes - off;
            } else {
                bridgeCommands(s_ring + off + 8, len);
                t += (8 + u64(len) + 7) & ~7ull;
            }
            s_ringDone.store(t, std::memory_order_release);
        }
    }
}

// Waits until the worker has handled every command handed over (it never sleeps with any left).
// Short: a few per frame, at the end of what the game issued since the last.
void workerDrain() {
    if (!s_workerOn || t_onWorker) return;
    const u64 h = s_ringHead.load(std::memory_order_relaxed);
    if (s_ringDone.load(std::memory_order_acquire) == h) return;
    const u64 t0 = tbNow();
    s_ringHead.notify_one();  // (it may have fallen asleep as the last command came)
    for (u32 i = 0; s_ringDone.load(std::memory_order_acquire) != h; i++) {
        if (i < 4000) {
            cpuRelax();
        } else {
            if ((i & 63) == 0) s_ringHead.notify_one();
            std::this_thread::yield();
        }
    }
    s_doneSeen = h;
    s_workerWaits++;
    s_workerWaitTb += tbNow() - t0;
}

void workerPush(const u8* p, u32 len) {
    const u64 rec = (8 + u64(len) + 7) & ~7ull;
    u64 h = s_ringHead.load(std::memory_order_relaxed);
    const u64 off = h % kRingBytes;
    const u64 pad = off + rec > kRingBytes ? kRingBytes - off : 0;
    // room: the worker's handled bytes are free again (a full ring waits for it); its done count is
    // read only when the last one read leaves too little
    if (h + pad + rec - s_doneSeen > kRingBytes) {
        for (u32 i = 0; h + pad + rec - (s_doneSeen = s_ringDone.load(std::memory_order_acquire)) > kRingBytes; i++) {
            if (i < 4000) {
                cpuRelax();
            } else {
                if ((i & 63) == 0) s_ringHead.notify_one();
                std::this_thread::yield();
            }
        }
    }
    u64 at = off;
    if (pad) {
        memcpy(s_ring + off, &kRingWrap, 4);
        at = 0;
    }
    const u32 head[2] = {len, 0};
    memcpy(s_ring + at, head, 8);
    memcpy(s_ring + at + 8, p, len);
    s_ringHead.store(h + pad + rec, std::memory_order_release);
    if (s_workerAsleep.load(std::memory_order_relaxed)) s_ringHead.notify_one();
}

// gx_fifo.cpp's sink: the commands the CP model takes from the FIFO or a display list, in runs.
// What must run on the game thread (see above), EFB copies, draw done and draw sync tokens, comes
// alone (gxSyncReg).
void commandSink(const u8* p, u32 len) {
    if (!s_workerOn || (p[0] == 0x61 && gxSyncReg(p[1]))) {
        workerDrain();
        bridgeCommands(p, len);
        return;
    }
    if (!s_inFrame) {  // the frame starts with the first one
        workerDrain();
        const u32 n = std::min(len, u32(s_bridgeSizer.length(p, len)));
        bridgeCommands(p, n);
        p += n;
        len -= n;
        if (!len) return;
    }
    if (!s_inFrame || len > kRingBytes / 4) {
        workerDrain();
        bridgeCommands(p, len);
        return;
    }
    workerPush(p, len);
}

void workerStart() {
    const char* env = getenv("R2_GX_WORKER");
    const unsigned threads = std::thread::hardware_concurrency();
    if (env && *env == '0') {
        logf("gfx", "GX worker off (R2_GX_WORKER=0): the bridge runs on the game thread");
        return;
    }
    if (!s_gxThread || threads < 4) {
        logf("gfx", "GX worker off (%s)", !s_gxThread ? "Aurora renders inline" : "fewer than 4 hardware threads");
        return;
    }
    s_ring = new u8[kRingBytes];
    s_workerOn = true;
    std::thread([] {
#if defined(__linux__)
        pthread_setname_np(pthread_self(), "GX worker");
#elif defined(_WIN32)
        profilerNameThread("GX worker");
#endif
        workerLoop();
    }).detach();
    logf("gfx", "GX worker on: the bridge's work for most commands on a thread of its own (R2_GX_WORKER=0: off)");
}

}  // namespace

// Aurora's FIFO has one writer: while a frame runs, the GX worker. An Aurora call that drains it from the game thread
// (AuroraSet*) as the worker writes a command took the buffer away half-written: Aurora's processor read past its
// end ("Reader overrun", BUGS-AND-FIXES 2.168). The worker finishes first.
void drainGxWorker() { workerDrain(); }

// The window's size for the Window size setting on display `display` (0: the primary one).
// Default: 1280x960, or on smaller screens (the Steam Deck's 1280x800 desktop) a 4:3 window that
// fits the usable area, as before. A chosen size larger than the usable area (minus room for the
// title bar) shrinks to fit, keeping its shape.
void windowStartSize(u32 display, int& w, int& h) {
    SDL_Rect usable{};
    const bool known = SDL_GetDisplayUsableBounds(display ? SDL_DisplayID(display) : SDL_GetPrimaryDisplay(), &usable) &&
                       usable.w > 0 && usable.h > 0;
    const settings::WindowSize choice = settings::get().windowSize;
    if (!settings::windowSizePixels(choice, w, h)) {
        w = 1280, h = 960;
        if (known && usable.h < 1000) {
            h = std::max(480, usable.h - 60);
            w = std::min(h * 4 / 3, std::max(640, usable.w));
        }
        return;
    }
    if (!known) return;
    const int maxW = usable.w, maxH = std::max(240, usable.h - 40);
    if (w > maxW || h > maxH) {
        const double k = std::min(double(maxW) / w, double(maxH) / h);
        const int cw = w, ch = h;
        w = std::max(320, int(w * k));
        h = std::max(240, int(h * k));
        logf("gfx", "window size %dx%d does not fit the screen (%dx%d usable): %dx%d", cw, ch, usable.w, usable.h, w, h);
    }
}

// The menu's Window size row: resize the window now and centre it on its display (in
// fullscreen nothing changes now; the setting applies to the window at the next start).
void applyWindowSize() {
    SDL_Window* win = aurora_get_window();
    if (!win || (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN)) return;
    const SDL_DisplayID display = SDL_GetDisplayForWindow(win);
    int w = 1280, h = 960;
    windowStartSize(u32(display), w, h);
    if (SDL_GetWindowFlags(win) & SDL_WINDOW_MAXIMIZED) SDL_RestoreWindow(win);
    SDL_SetWindowSize(win, w, h);
    SDL_SetWindowPosition(win, int(SDL_WINDOWPOS_CENTERED_DISPLAY(display)), int(SDL_WINDOWPOS_CENTERED_DISPLAY(display)));
    logf("gfx", "window size: %dx%d (%s)", w, h, settings::windowSizeName(settings::get().windowSize));
}

bool init(int argc, char** argv, std::string& disc, const std::string& discNote) {
    AuroraConfig cfg{};
    cfg.appName = "Red Two";
    // Pipeline cache and other Aurora files: %APPDATA%\Red Two for the player. Automated runs
    // (R2_BACKGROUND, R2_HEADLESS or R2_INPUT) keep their own in build/test_cache, so debugging
    // overrides never leave pipelines in the player's cache (Aurora warms the whole cache at
    // startup: one bad entry crashed every start). R2_CACHE_DIR picks any directory.
    static std::string cacheDir;
    if (const char* dir = getenv("R2_CACHE_DIR")) cacheDir = dir;
    else if (envFlag("R2_BACKGROUND") || envFlag("R2_HEADLESS") || getenv("R2_INPUT")) cacheDir = "build/test_cache/";
    else if (mods::dataDirGiven()) cacheDir = mods::userDir() + "cache/";  // (RecompLauncher's data folder)
    else if (mods::portable()) cacheDir = mods::userDir();  // (else Aurora's own: %APPDATA%\Red Two, the same)
    if (!cacheDir.empty()) {
        std::error_code ec;
        std::filesystem::create_directories(cacheDir, ec);
        cfg.cachePath = cacheDir.c_str();
        cfg.userPath = cacheDir.c_str();  // controller/keyboard bindings (input.json) too
    }
    cfg.desiredBackend = BACKEND_AUTO;
    // R2_BACKEND=vulkan|d3d12|d3d11|metal|opengl|opengles: another graphics API than the platform's
    // first choice (tests: Linux players draw through Vulkan, Windows defaults to D3D12)
    if (const char* b = getenv("R2_BACKEND")) {
        static const struct {
            const char* name;
            AuroraBackend backend;
        } kBackends[] = {{"vulkan", BACKEND_VULKAN}, {"d3d12", BACKEND_D3D12}, {"d3d11", BACKEND_D3D11},
                         {"metal", BACKEND_METAL},   {"opengl", BACKEND_OPENGL}, {"opengles", BACKEND_OPENGLES}};
        for (const auto& k : kBackends)
            if (!strcmp(b, k.name)) cfg.desiredBackend = k.backend;
        logf("gfx", "R2_BACKEND=%s: %s", b, cfg.desiredBackend == BACKEND_AUTO ? "unknown, the platform's choice" : "asked for");
    }
    cfg.msaa = settings::get().msaa >= 4 ? 4 : 1;  // (WebGPU: 1 or 4 samples)
    cfg.vsync = settings::get().vsync;  // (the game paces itself on its emulated retrace either way)
    s_testClear = envFlag("R2_GFX_TEST");
    if (const char* d = getenv("R2_GX_DUMP")) {
        char* end = nullptr;
        if (*d == 't') {
            end = const_cast<char*>(d);
            while (*end == 't') {
                s_dumpTimes.push_back(u64(strtod(end + 1, &end) * double(kTbClock)));
                if (*end == ';' || *end == '+') end++;
            }
            s_dumpAtTb = s_dumpTimes.front();
            s_dumpTimes.erase(s_dumpTimes.begin());
        } else {
            s_dumpFrame = strtoull(d, &end, 10);
        }
        if (end && *end == ',') s_dumpCount = strtoull(end + 1, nullptr, 10);
    }
    s_xfb = !envFlag("R2_NO_XFB");
    s_copyLog = envFlag("R2_COPY_LOG");
    cfg.emulateXfb = s_xfb;
    // The lighting engine's normal target and the bloom's glow target on from the start (Aurora patch 0046), so its
    // shader warmup is queued once, for the layout the levels draw with (sceneTargetsEarly below is then a no-op,
    // and only turns them on when the launcher switched the setting on after the start).
    {
        const gfxsettings::Values gv = gfxsettings::current();
        cfg.startNormalTarget = gv.lighting;
        cfg.startGlowTarget = gv.bloom && gv.glowMasks;
    }
    // (Linux desktops match the window to red-two.desktop - the AppImage's - by this id)
    SDL_SetHint(SDL_HINT_APP_ID, "red-two");
    {
        // the Window size setting (launcher SCREEN page); Default: 1280x960, fitted to short screens
        int w = 1280, h = 960;
        if (SDL_InitSubSystem(SDL_INIT_VIDEO)) windowStartSize(0, w, h);
        cfg.windowWidth = u32(w);
        cfg.windowHeight = u32(h);
    }
    if (const char* ws = getenv("R2_WINDOW")) {  // R2_WINDOW=<w>x<h> (screenshots)
        unsigned w = 0, h = 0;
        if (sscanf(ws, "%ux%u", &w, &h) == 2 && w >= 320 && h >= 240) {
            cfg.windowWidth = w;
            cfg.windowHeight = h;
        }
    }
    cfg.windowPosX = -1;
    cfg.windowPosY = -1;
    cfg.logCallback = logCallback;
    cfg.imGuiInitCallback = [](const AuroraWindowSize* size) { menuImGuiInit(size); };
    // Controllers keep working when the window is not focused (SDL drops their events
    // otherwise, and a window started from another program often opens unfocused). Not for
    // automated runs: someone's controller must not steer a scripted test (R2_BG_PADS=0/1
    // overrides).
    const char* bgPads = getenv("R2_BG_PADS");
    cfg.allowJoystickBackgroundEvents = bgPads ? *bgPads == '1'
                                               : !envFlag("R2_BACKGROUND") && !envFlag("R2_HEADLESS") && !getenv("R2_INPUT");
    cfg.logLevel = envFlag("R2_AURORA_DEBUG") ? LOG_DEBUG : LOG_INFO;
    {
        const char* t = getenv("R2_GX_THREAD");
        s_gxThread = !t || *t != '0';
    }
    cfg.gxProcessingMode = s_gxThread ? GX_PROCESSING_THREAD : GX_PROCESSING_INLINE;
    cfg.mem1Size = 0;
    cfg.mem2Size = 0;
    if (envFlag("R2_HEADLESS")) cfg.surface.type = AURORA_SURFACE_HEADLESS;
    cfg.startFullscreen = settings::fullscreenNow();
    for (int i = 1; i < argc; i++)
        if (!strcmp(argv[i], "--fullscreen")) cfg.startFullscreen = settings::get().fullscreen = true;
    // R2_BACKGROUND: automated runs - the window opens behind everything without taking focus
    // (it still renders, and PrintWindow can capture it).
    const bool background = envFlag("R2_BACKGROUND");
    if (background) {
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_SHOWN, "0");
        SDL_SetHint(SDL_HINT_WINDOW_ACTIVATE_WHEN_RAISED, "0");
    }
    // Controllers are updated on the input thread (input.cpp): SDL's device scans take seconds
    // on some machines, and the event pump would run them on the game's thread.
    SDL_SetHint(SDL_HINT_AUTO_UPDATE_JOYSTICKS, "0");
#ifdef R2_HAS_ICON
    // the icon built into the exe (res/red_two.rc) for the window and taskbar too
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
#endif
    // The ubershader mode before Aurora loads the pipeline cache: with them off, the uber
    // pipelines are neither derived from the cached shaders nor built from their stored rows
    // (patch 0028) - Aurora's own default is on, and applyDisplaySettings below comes too late.
    AuroraSetUberShaders(uberShaderMode());
    if (!cacheDir.empty()) {
        cacheguard::begin(std::filesystem::path(cacheDir));
    } else if (char* pref = SDL_GetPrefPath(nullptr, cfg.appName)) {  // (Aurora's own folder, as it picks it)
        cacheguard::begin(std::filesystem::path(pref));
        SDL_free(pref);
    }
    const AuroraInfo info = aurora_initialize(argc, argv, &cfg);
    if (background) {
        if (SDL_Window* w = aurora_get_window()) {
            if (void* hwnd = SDL_GetPointerProperty(SDL_GetWindowProperties(w), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr))
                sendToBack(hwnd);
        }
    }
    applyDisplaySettings();  // (also the ubershader mode)
    mods::texturesInit();  // texture packs (Dolphin's format) into Aurora's replacement registry
    buttonIconsUpdate();   // Xbox button prompts (button_icons.cpp)
    static const char* backends[] = {"auto", "D3D11", "D3D12", "Metal", "Vulkan", "OpenGL", "OpenGL ES", "WebGPU", "null"};
    logf("gfx", "Aurora up: %s backend, window %ux%u, display %d Hz, V-Sync %s (frame rate %d)", backends[info.backend],
         info.windowSize.width, info.windowSize.height, displayRefreshHz(), settings::get().vsync ? "on" : "off",
         settings::get().fps);
    input::init(true);  // (before the launcher: the controllers drive it)
    // the launcher; also when there is no usable disc (it asks for one: setting off or not)
    launcherSetDisc(disc, discNote);
    if (disc.empty() || launcherWanted(argc, argv)) {
        if (disc.empty()) logf("disc", "none found: the launcher asks for it%s%s", discNote.empty() ? "" : ": ", discNote.c_str());
        runLauncher();
        disc = launcherDisc();
    }
    sceneTargetsEarly();
    precompileShaders();
    s_enabled = true;
    workerStart();
    gxSetSink(commandSink);
    gxSetSyncHook(gpSync);
    return true;
}

// R2_RESIZE="<seconds>:<w>x<h>[,...]": resize the window at those times (tests of what a
// player's resizing does, e.g. with the aspect matching the window)
static void scriptedResize() {
    struct Resize {
        u64 tb;
        int w, h;
    };
    static std::vector<Resize> list = [] {
        std::vector<Resize> v;
        if (const char* e = getenv("R2_RESIZE")) {
            for (const char* p = e; *p;) {
                double s = 0;
                int w = 0, h = 0;
                if (sscanf(p, "%lf:%dx%d", &s, &w, &h) == 3 && w >= 160 && h >= 120)
                    v.push_back({u64(s * double(kTbClock)), w, h});
                const char* comma = strchr(p, ',');
                if (!comma) break;
                p = comma + 1;
            }
        }
        return v;
    }();
    if (list.empty()) return;
    static const u64 start = tbNow();
    if (tbNow() - start < list.front().tb) return;
    if (SDL_Window* w = aurora_get_window()) {
        SDL_SetWindowSize(w, list.front().w, list.front().h);
        logf("gfx", "R2_RESIZE: window %dx%d", list.front().w, list.front().h);
    }
    list.erase(list.begin());
}

void vblank() {
    s_vblanks++;
    if (!s_enabled) return;
    scriptedResize();
    hotkeys::tick();  // (before the game's input: a hotkey's buttons are muted for it)
    screenshot::tick();
    input::poll();
    // Keep the window responsive (and closable) while the game is not presenting: loading
    // screens, or a frame that never ends. Polling only reads SDL events, so it is safe mid-frame
    // (with the GX worker idle: a resize reaches Aurora).
    if (tbNow() - s_lastPollTb > kTbClock / 10) {
        workerDrain();
        pollEvents();
    }
}

u64 frames() { return s_frames; }

std::string stats() {
    const AuroraStats* st = aurora_get_stats();
    if (!st) return {};
    char b[320];
    snprintf(b, sizeof b,
             "aurora: %u draws (%u merged), pipelines %u queued %u created, %u skipped %u uber draws, %u KiB verts, "
             "%u KiB tex upload; arrays sent: %llu (%llu MiB)",
             st->drawCallCount, st->mergedDrawCallCount, st->queuedPipelines, st->createdPipelines, st->skippedDraws,
             st->uberDraws, st->lastVertSize / 1024,
             st->lastTextureUploadSize / 1024, (unsigned long long)s_arraySends, (unsigned long long)(s_arrayBytes >> 20));
    s_arraySends = s_arrayBytes = 0;
    std::string out = b;
    if (mods::loadedTextureCount()) out += "; " + mods::textureStats();
    return out;
}

void dumpNextFrame() {
    if (!s_dump) s_dumpFrame = s_frames + 1, s_dumpCount = 1;
}
}  // namespace rt::gfx

// --- save states ----------------------------------------------------------------------------
// The register state the stream built (BP, CP, XF as loaded, palette loads) is part of a state.
// After a load it goes to Aurora again through onCommand, as the game's own writes would
// (actions left out: EFB copies, palette loads, draw done and tokens), so Aurora's state, which
// belongs to the session's own timeline, matches the restored game. Textures and arrays are
// sent again at their next use; one frame may mix the two timelines.
namespace rt::gfx {
namespace {
struct TlutRec {
    u32 tmem, addr, entries;
};
bool replayedBp(u32 reg) {
    switch (reg) {
    case 0x45: case 0x47: case 0x48:  // draw done, tokens
    case 0x52:                        // EFB copy
    case 0x64: case 0x65: case 0x66:  // palette load, texture cache invalidation
    case 0x67:                        // performance counters
    case kScreenSpaceMarker:
    case 0xFE:                        // mask
        return false;
    default:
        return true;
    }
}
}  // namespace

void gpuDrain() { gpSync(); }

void bridgeSaveState(state::Writer& w) {
    workerDrain();  // (the shadows as the commands so far left them)
    w.section("GFX ");
    w.pod(s_bp);
    w.pod(s_bpValid);
    w.pod(s_bpMask);
    w.pod(s_cp);
    w.pod(s_cpValid);
    w.pod(s_xfMem);
    w.pod(s_xfBlock);
    std::vector<TlutRec> tluts;
    for (const auto& [tmem, ld] : s_tlutLoads) tluts.push_back({tmem, ld.addr, ld.entries});
    w.vec(tluts);
    w.pod(s_screenSpaceWindow);
    w.pod(s_fillWindow);
}

void bridgeLoadState(state::Reader& r) {
    workerDrain();
    r.section("GFX ");
    r.pod(s_bp);
    r.pod(s_bpValid);
    r.pod(s_bpMask);
    r.pod(s_cp);
    r.pod(s_cpValid);
    r.pod(s_xfMem);
    r.pod(s_xfBlock);
    std::vector<TlutRec> tluts;
    r.vec(tluts);
    s_tlutLoads.clear();
    for (const TlutRec& t : tluts) s_tlutLoads[t.tmem] = {t.addr, t.entries};
    r.pod(s_screenSpaceWindow);
    r.pod(s_fillWindow);
}

void bridgeAfterLoad() {
    if (!s_enabled) return;
    workerDrain();  // (the replay below runs here, on the game thread)
    s_tintWindow = false;
    s_skyWindow = s_noShadowWindow = false;
    s_zWriteWindow = false;
    s_hullOpen = false;
    s_pickOpen = false;
    s_wireOpen = false;
    s_scorchOpen = false;
    s_latePasses = {};
    s_light = LightFilter{};  // (a load comes back with the game's own light; environment.cpp sends its filter again)
    const u32 mask = s_bpMask;
    std::vector<u8> cmd;
    auto put32 = [&](u32 v) {
        for (int s = 24; s >= 0; s -= 8) cmd.push_back(u8(v >> s));
    };
    for (u32 reg = 0; reg < 256; reg++) {  // CP (array bases included: the bridge keeps those)
        if (!s_cpValid[reg]) continue;
        cmd = {0x08, u8(reg)};
        put32(s_cp[reg]);
        bridgeCommands(cmd.data(), u32(cmd.size()));
    }
    for (u32 a = 0; a < kXfShadow; a++) {  // XF, in the blocks the game loaded
        const u32 n = std::min<u32>(s_xfBlock[a], kXfShadow - a);
        if (!n) continue;
        cmd = {0x10};
        put32(((n - 1) << 16) | a);
        for (u32 i = 0; i < n; i++) put32(s_xfMem[a + i]);
        bridgeCommands(cmd.data(), u32(cmd.size()));
    }
    for (u32 reg = 0; reg < 256; reg++) {  // BP
        if (!s_bpValid[reg] || !replayedBp(reg)) continue;
        cmd = {0x61};
        put32((reg << 24) | (s_bp[reg] & 0xFFFFFF));
        bridgeCommands(cmd.data(), u32(cmd.size()));
    }
    sendScissor();
    sendProjection();
    if (mask != 0xFFFFFF) {  // the game's pending BP mask (its next write takes it)
        s_bpMask = mask;
        fifo::write_u8(0x61);
        fifo::write_u32(0xFE000000u | mask);
    }
    for (Array& a : s_arrays) a.sentSize = 0;
    for (TexMap& t : s_tex) {
        t.dirty = true;
        t.glowSent = glow::Bind{~0u};
    }
    for (TlutSlot& t : s_tlutSlots) t = TlutSlot{};
    for (auto& [key, t] : s_texInfo) {
        t.frame = ~0ull;
        t.hashTb = 0;
    }
    setMenuTiling(false);
    logf("state", "renderer state replayed");
}

}  // namespace rt::gfx

namespace rt {
double frameRateHz() { return gfx::retraceHz(); }
// A cinematic skip runs the game flat out: frames must not wait for the display meanwhile.
void presentPaced(bool on) { aurora_enable_vsync(on && settings::get().vsync); }
}  // namespace rt
