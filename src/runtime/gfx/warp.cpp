// Screen warp (warp.h). Game thread: set / mark / run (push the work); render worker thread: the custom draw.
#include "warp.h"
#include "mat4.h"

#include "../game_addrs.h"
#include "../gfx_settings.h"
#include "../runtime.h"
#include "../terrain.h"

#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>
#include "../../../extern/aurora/lib/gx/gx.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace rt::gfx::warp {
namespace {

// --- render worker thread --------------------------------------------------------------------

// u.s[i]: the spot's centre (pixels), radius (pixels), strength; u.t[i].x its shape; u.n.x how many
const char* kWarpShader = R"(
struct U {
    s: array<vec4f, 8>,
    t: array<vec4f, 8>,
    n: vec4f,
};
@group(0) @binding(0) var snap: texture_2d<f32>;
@group(0) @binding(1) var<uniform> u: U;

// bilinear by hand (the picture's copy may be a format that cannot be filtered)
fn texel(c: vec2i, m: vec2i) -> vec4f { return textureLoad(snap, clamp(c, vec2i(0), m), 0); }
fn bilinear(q: vec2f) -> vec4f {
    let m = vec2i(textureDimensions(snap)) - 1;
    let x = q - 0.5;
    let i = vec2i(floor(x));
    let f = x - floor(x);
    let a = mix(texel(i, m), texel(i + vec2i(1, 0), m), f.x);
    let b = mix(texel(i + vec2i(0, 1), m), texel(i + vec2i(1, 1), m), f.x);
    return mix(a, b, f.y);
}

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], 0.0, 1.0);
}

@fragment
fn fs_main(@builtin(position) p: vec4f) -> @location(0) vec4f {
    var q = p.xy;
    var moved = false;
    let n = i32(u.n.x);
    for (var i = 0; i < n; i++) {
        let s = u.s[i];
        let d = p.xy - s.xy;
        let r = length(d);
        if (r >= s.z || s.z < 1.0) { continue; }
        let t = r / s.z;
        if (u.t[i].x < 0.5) {
            // lens: look further out the nearer the middle (the background squeezed round the hole), none at the edge
            let k = (1.0 - t) * (1.0 - t);
            q += d * (s.w * k);
        } else {
            // shock: a band just inside the radius pushes the picture out (smooth to nothing at both of its sides)
            let b = clamp(1.0 - abs(t - 0.8) / 0.2, 0.0, 1.0);
            if (r > 0.001) { q -= d / r * (s.w * s.z * 0.15 * b * b); }
        }
        moved = true;
    }
    if (!moved) { discard; }
    // the screen's own edges stay put (pulled-in picture from past the edge showed the borders bending:
    // 2026-12-07, the black and grey bands curving in)
    let size = vec2f(textureDimensions(snap));
    let edge = min(min(p.x, size.x - p.x), min(p.y, size.y - p.y));
    let fade = smoothstep(0.0, 0.15 * min(size.x, size.y), edge);
    return bilinear(p.xy + (q - p.xy) * fade);
}
)";

// Heat haze over our water plane (2026-12-16, terrain.set_look water_haze): every pixel's world height from the depth
// snapshot. Two parts: the surface itself (the lava, and what stands right at its line) shimmers from any height, fading
// over kSurfaceLayer units above the line; and the hot air, thickest at the plane and thinning out over kHazeLayer units,
// bends what is seen through a lot of it (the camera's height to the pixel's, as far as it reaches: low over the lava,
// the far shore and mountains shimmer too). (First version: the air part only, invisible from a craft's height over
// small lava pools, BUGS-AND-FIXES 2.112.)
// The shimmer belongs to the world (2.113: it was screen noise, so turning the camera made it race): a 3D noise of the
// pixel's world position, rising with time, gives a world vector; the picture is moved by that vector as seen from
// the camera. Its cells grow with the distance in steps of two (two steps blended), so far away it doesn't sparkle and
// flying nearer doesn't make it crawl. u.inv_proj: NDC -> view; u.wx / wy / wz: view -> world rows (xyz) and the eye
// (w); u.vp: the render viewport; u.depth: offset, range, 1 = reversed z, the cleared (sky) depth; u.p: the plane's y,
// strength, seconds
const char* kHazeShader = R"(
struct U {
    inv_proj: mat4x4f,
    wx: vec4f,
    wy: vec4f,
    wz: vec4f,
    vp: vec4f,
    depth: vec4f,
    p: vec4f,
};
@group(0) @binding(0) var snap: texture_2d<f32>;
@group(0) @binding(1) var depth_tex: texture_2d<f32>;
@group(0) @binding(2) var<uniform> u: U;

const kSurfaceLayer = 45.0;  // world units over the line: the surface shimmer fades out (1 / e)
const kHazeLayer = 90.0;   // world units: the hot air's thickness (1 / e)
const kHazeReach = 1500.0; // world units of line of sight through it at the plane for most of the shimmer
const kSkyDist = 30000.0;
const kCellPerDist = 0.02;  // a noise cell's size per unit of distance (about 2% of the picture's height)
const kRise = 1.6;          // cells a second the pattern rises

fn texel(c: vec2i, m: vec2i) -> vec4f { return textureLoad(snap, clamp(c, vec2i(0), m), 0); }
fn bilinear(q: vec2f) -> vec4f {
    let m = vec2i(textureDimensions(snap)) - 1;
    let x = q - 0.5;
    let i = vec2i(floor(x));
    let f = x - floor(x);
    let a = mix(texel(i, m), texel(i + vec2i(1, 0), m), f.x);
    let b = mix(texel(i + vec2i(0, 1), m), texel(i + vec2i(1, 1), m), f.x);
    return mix(a, b, f.y);
}
fn hash3(p: vec3i) -> vec3f {  // three values 0..1 for a lattice point
    var h = (u32(p.x) * 0x8da6b343u) ^ (u32(p.y) * 0xd8163841u) ^ (u32(p.z) * 0xcb1ab31fu);
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    h = h ^ (h >> 16u);
    let g = h * 0x9e3779b9u;
    return vec3f(f32(h & 0x3ffu), f32((h >> 10u) & 0x3ffu), f32(g >> 22u)) / 1023.0;
}
fn vnoise3(p: vec3f) -> vec3f {  // a smooth vector noise, each part 0..1
    let i = vec3i(floor(p));
    let f = p - floor(p);
    let w = f * f * (3.0 - 2.0 * f);
    let x0 = mix(mix(hash3(i), hash3(i + vec3i(1, 0, 0)), w.x), mix(hash3(i + vec3i(0, 1, 0)), hash3(i + vec3i(1, 1, 0)), w.x), w.y);
    let x1 = mix(mix(hash3(i + vec3i(0, 0, 1)), hash3(i + vec3i(1, 0, 1)), w.x),
                 mix(hash3(i + vec3i(0, 1, 1)), hash3(i + vec3i(1, 1, 1)), w.x), w.y);
    return mix(x0, x1, w.z);
}

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], 0.0, 1.0);
}

@fragment
fn fs_main(@builtin(position) fp: vec4f) -> @location(0) vec4f {
    let uv = (fp.xy - u.vp.xy) / u.vp.zw;
    if (any(uv < vec2f(0.0)) || any(uv > vec2f(1.0))) { discard; }
    let dims = vec2i(textureDimensions(depth_tex));
    let d = textureLoad(depth_tex, clamp(vec2i(fp.xy), vec2i(0), dims - 1), 0).r;
    let sky = select(d >= u.depth.w, d <= u.depth.w, u.depth.z > 0.5);
    let zn = select((d - u.depth.x) / u.depth.y, 0.5, sky);
    let h = vec4f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, zn, 1.0) * u.inv_proj;
    if (abs(h.w) < 1e-12) { discard; }
    var v = h.xyz / h.w;
    if (sky) { v = normalize(v) * kSkyDist; }
    let dist = length(v);
    let world = vec3f(dot(u.wx.xyz, v) + u.wx.w, dot(u.wy.xyz, v) + u.wy.w, dot(u.wz.xyz, v) + u.wz.w);
    // the hot air the line of sight crosses: density exp(-height / layer) from the eye's height to the pixel's
    let h0 = max(u.wy.w - u.p.x, 0.0);
    let h1 = max(world.y - u.p.x, 0.0);
    let e0 = exp(-h0 / kHazeLayer);
    let e1 = exp(-h1 / kHazeLayer);
    var mean = e0;
    if (abs(h1 - h0) > 0.5) { mean = (e0 - e1) * kHazeLayer / (h1 - h0); }
    let air = 1.0 - exp(-dist * mean / kHazeReach);
    let surface = exp(-h1 / kSurfaceLayer);
    let heat = u.p.y * min(1.0, air + 0.8 * surface) * smoothstep(20.0, 300.0, dist);
    if (heat < 0.004) { discard; }
    // the shimmer: a world vector from the noise at this world spot (two cell sizes round kCellPerDist x distance,
    // blended), rising with time; then that vector as the camera sees it (world -> view: the rows' transpose)
    let lv = log2(max(dist * kCellPerDist, 1.0));
    let k = floor(lv);
    let c0 = exp2(k);
    let rise = vec3f(0.0, u.p.z * kRise, 0.0);
    let n = mix(vnoise3(world / c0 - rise), vnoise3(world / (c0 * 2.0) - rise + vec3f(17.0, 5.0, 11.0)), lv - k) * 2.0 - 1.0;
    let nv = vec3f(u.wx.x * n.x + u.wy.x * n.y + u.wz.x * n.z, u.wx.y * n.x + u.wy.y * n.y + u.wz.y * n.z, 0.0);
    let o = vec2f(nv.x, -nv.y) * 0.75;
    let size = vec2f(textureDimensions(snap));
    let edge = min(min(fp.x, size.x - fp.x), min(fp.y, size.y - fp.y));
    let fade = smoothstep(0.0, 0.05 * min(size.x, size.y), edge);
    return bilinear(fp.xy + o * (heat * fade * u.vp.w * 0.014));
}
)";
constexpr size_t kHazeUniforms = 160;  // (U above: a mat4x4f and six vec4f)

// a full-screen pipeline drawing into the scene colour only, one per render target layout
wgpu::RenderPipeline makePipeline(const aurora::gfx::DrawContext& ctx, const wgpu::BindGroupLayout& bgl, const char* code,
                                  const char* label) {
    const auto& layout = ctx.layout;
    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = code;
    const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = label};
    const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
    const wgpu::PipelineLayoutDescriptor pld{.label = label, .bindGroupLayoutCount = 1, .bindGroupLayouts = &bgl};
    std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
    for (u32 i = 0; i < layout.colorAttachmentCount; i++)
        targets[i] = {.format = layout.colorAttachments[i].format,
                      .writeMask = i == aurora::gfx::SceneColorAttachmentIndex ? wgpu::ColorWriteMask::All
                                                                               : wgpu::ColorWriteMask::None};
    const wgpu::FragmentState fs{
        .module = module, .entryPoint = "fs_main", .targetCount = layout.colorAttachmentCount, .targets = targets.data()};
    const wgpu::DepthStencilState ds{
        .format = layout.depthStencilFormat, .depthWriteEnabled = false, .depthCompare = wgpu::CompareFunction::Always};
    const wgpu::RenderPipelineDescriptor rd{
        .label = label,
        .layout = ctx.device.CreatePipelineLayout(&pld),
        .vertex = {.module = module, .entryPoint = "vs_main"},
        .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList},
        .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
        .multisample = {.count = layout.sampleCount},
        .fragment = &fs,
    };
    return ctx.device.CreateRenderPipeline(&rd);
}

// (Aurora copies at most 128 bytes with a custom draw: 176 was refused, so nothing was drawn)
struct Payload {
    WGPUTextureView snap;     // the picture so far (a reference held for the draw)
    float ndc[kMaxSpots][4];  // centre x, y (NDC, y up), radius (NDC x units; < 0 = the shock shape), strength
    u32 n;
};
static_assert(sizeof(Payload) <= 128);

void warpDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
              void*) {
    if (size != sizeof(Payload)) return;
    Payload pl;
    memcpy(&pl, payload, sizeof pl);
    const wgpu::TextureView snap = wgpu::TextureView::Acquire(pl.snap);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount || !snap || !pl.n) return;
    static wgpu::BindGroupLayout bgl;
    static std::unordered_map<u64, wgpu::RenderPipeline> pipes;  // one per render target layout
    if (!bgl) {
        const wgpu::BindGroupLayoutEntry e[2] = {
            {.binding = 0,
             .visibility = wgpu::ShaderStage::Fragment,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat,
                         .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 1,
             .visibility = wgpu::ShaderStage::Fragment,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = 272}},
        };
        const wgpu::BindGroupLayoutDescriptor bd{.label = "warp", .entryCount = 2, .entries = e};
        bgl = ctx.device.CreateBindGroupLayout(&bd);
    }
    wgpu::RenderPipeline& pipe = pipes[layout.key];
    if (!pipe) pipe = makePipeline(ctx, bgl, kWarpShader, "warp");
    const u32 w = layout.colorAttachments[0].width, h = layout.colorAttachments[0].height;
    // NDC -> pixels (y down); its own small buffer each draw (more than one warp a frame must not share one)
    float u[68] = {};
    for (u32 i = 0; i < pl.n; i++) {
        u[i * 4 + 0] = (pl.ndc[i][0] * 0.5f + 0.5f) * float(w);
        u[i * 4 + 1] = (0.5f - pl.ndc[i][1] * 0.5f) * float(h);
        u[i * 4 + 2] = std::abs(pl.ndc[i][2]) * 0.5f * float(w);
        u[i * 4 + 3] = pl.ndc[i][3];
        u[32 + i * 4] = pl.ndc[i][2] < 0.f ? 1.f : 0.f;
    }
    u[64] = float(pl.n);
    const wgpu::BufferDescriptor ubd{
        .label = "warp", .usage = wgpu::BufferUsage::Uniform, .size = sizeof u, .mappedAtCreation = true};
    const wgpu::Buffer buf = ctx.device.CreateBuffer(&ubd);
    memcpy(buf.GetMappedRange(0, sizeof u), u, sizeof u);
    buf.Unmap();
    const wgpu::BindGroupEntry e[2] = {{.binding = 0, .textureView = snap}, {.binding = 1, .buffer = buf, .size = sizeof u}};
    const wgpu::BindGroupDescriptor bgd{.label = "warp", .layout = bgl, .entryCount = 2, .entries = e};
    pass.SetPipeline(pipe);
    pass.SetBindGroup(0, ctx.device.CreateBindGroup(&bgd));
    pass.SetViewport(0.f, 0.f, float(w), float(h), 0.f, 1.f);
    pass.SetScissorRect(0, 0, w, h);
    pass.Draw(3);
}

struct HazePayload {
    WGPUTextureView snap, depth;  // the picture and its depth so far (references held for the draw)
    aurora::gfx::Range uniforms;  // kHazeShader's U
};

void hazeDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
              void*) {
    if (size != sizeof(HazePayload)) return;
    HazePayload pl;
    memcpy(&pl, payload, sizeof pl);
    const wgpu::TextureView snap = wgpu::TextureView::Acquire(pl.snap), depth = wgpu::TextureView::Acquire(pl.depth);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount || !snap || !depth) return;
    static wgpu::BindGroupLayout bgl;
    static std::unordered_map<u64, wgpu::RenderPipeline> pipes;
    if (!bgl) {
        const auto tex = [](u32 b) {
            return wgpu::BindGroupLayoutEntry{.binding = b, .visibility = wgpu::ShaderStage::Fragment,
                                              .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat,
                                                          .viewDimension = wgpu::TextureViewDimension::e2D}};
        };
        const wgpu::BindGroupLayoutEntry e[3] = {
            tex(0), tex(1),
            {.binding = 2, .visibility = wgpu::ShaderStage::Fragment,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = kHazeUniforms}},
        };
        const wgpu::BindGroupLayoutDescriptor bd{.label = "haze", .entryCount = 3, .entries = e};
        bgl = ctx.device.CreateBindGroupLayout(&bd);
    }
    wgpu::RenderPipeline& pipe = pipes[layout.key];
    if (!pipe) pipe = makePipeline(ctx, bgl, kHazeShader, "haze");
    const u32 w = layout.colorAttachments[0].width, h = layout.colorAttachments[0].height;
    const wgpu::BindGroupEntry e[3] = {
        {.binding = 0, .textureView = snap},
        {.binding = 1, .textureView = depth},
        {.binding = 2, .buffer = ctx.uniformBuffer, .offset = pl.uniforms.offset, .size = kHazeUniforms},
    };
    const wgpu::BindGroupDescriptor bgd{.label = "haze", .layout = bgl, .entryCount = 3, .entries = e};
    pass.SetPipeline(pipe);
    pass.SetBindGroup(0, ctx.device.CreateBindGroup(&bgd));
    pass.SetViewport(0.f, 0.f, float(w), float(h), 0.f, 1.f);
    pass.SetScissorRect(0, 0, w, h);
    pass.Draw(3);
}

// --- game thread ------------------------------------------------------------------------------

// this world pass's heat haze (terrain::waterHaze; off: none): the view, the plane's height, strength, seconds
struct Haze {
    bool on = false;
    float rot[9] = {};  // world -> view rotation (rows)
    float eye[3] = {};
    float y = 0, strength = 0, time = 0;
};
Haze hazeNow() {
    Haze h;
    if (!gfxsettings::heatHaze() || !::rt::terrain::waterHaze(h.y, h.strength)) return h;  // (graphics.json heat_haze)
    const u32 view = peekGuest32(gaddr::kViewPtr);
    if (!guestPtr(view)) return h;
    for (u32 i = 0; i < 3; i++) h.eye[i] = bflt(peekGuest32(view + 0x24 + 4 * i));
    for (u32 r = 0; r < 3; r++)
        for (u32 c = 0; c < 3; c++) h.rot[r * 3 + c] = bflt(peekGuest32(view + 0x74 + r * 16 + c * 4));
    for (float v : h.eye)
        if (!std::isfinite(v)) return h;
    static const auto t0 = std::chrono::steady_clock::now();
    h.time = float(std::fmod(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count(), 3600.0));
    h.on = true;
    return h;
}
std::array<Haze, 4> s_hazeQueue;
aurora::gfx::DrawTypeId s_hazeType = aurora::gfx::InvalidDrawType;

// at the marker: the picture and its depth so far, drawn back shimmering
void hazeRun(const Haze& hz) {
    const auto& gx = aurora::gx::g_gxState;
    if (gx.projType != GX_PERSPECTIVE) return;
    struct {
        float invProj[16];
        float wx[4], wy[4], wz[4], vp[4], depth[4], p[4];
    } u{};
    static_assert(sizeof u == kHazeUniforms);
    // the projection as Aurora's own vertex shaders get it (as fog_volume.cpp), inverted
    auto proj = gx.proj;
    if constexpr (aurora::gx::UseReversedZ) proj.m2 = proj.m2 * aurora::Vec4<float>{-1.f, -1.f, -1.f, -1.f};
    else proj.m2 = proj.m2 + proj.m3;
    aurora::gx::apply_widescreen_scale(proj);
    float P[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) P[r * 4 + c] = proj[r][c];
    if (!invert4(P, u.invProj)) return;
    const auto& rv = gx.renderViewport;
    if (!(rv.width > 1.f) || !(rv.height > 1.f)) return;
    u.vp[0] = rv.left, u.vp[1] = rv.top, u.vp[2] = rv.width, u.vp[3] = rv.height;
    const auto& vp = gx.logicalViewport;
    const bool rev = aurora::gx::UseReversedZ;
    u.depth[0] = rev ? 1.f - vp.zfar : vp.znear;
    u.depth[1] = vp.zfar - vp.znear;
    if (std::abs(u.depth[1]) < 1e-6f) return;
    u.depth[2] = rev ? 1.f : 0.f;
    u.depth[3] = rev ? 1e-5f : 1.f - 1e-5f;
    // view -> world: the rotation's transpose, and the eye
    float* const rows[3] = {u.wx, u.wy, u.wz};
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 3; k++) rows[i][k] = hz.rot[k * 3 + i];
        rows[i][3] = hz.eye[i];
    }
    u.p[0] = hz.y, u.p[1] = hz.strength, u.p[2] = hz.time;
    if (s_hazeType == aurora::gfx::InvalidDrawType) {
        s_hazeType = aurora::gfx::register_draw_type({.label = "haze", .draw = hazeDraw});
        logf("terrain", "heat haze first used");
    }
    HazePayload pl{};
    pl.uniforms = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&u), sizeof u);
    if (!pl.uniforms.size) return;
    aurora::gfx::ResolvedTargets out;
    if (!aurora::gfx::resolve_pass({.color = true, .depth = true}, out) || !out.color || !out.depth) return;
    pl.snap = out.color.Get(), pl.depth = out.depth.Get();
    wgpuTextureViewAddRef(pl.snap);
    wgpuTextureViewAddRef(pl.depth);
    if (!aurora::gfx::push_custom_draw(s_hazeType, &pl, sizeof pl)) {
        wgpuTextureViewRelease(pl.snap);
        wgpuTextureViewRelease(pl.depth);
        static bool s_told = false;
        if (!s_told) s_told = true, logf("terrain", "heat haze: Aurora refused the draw");
    }
}

std::vector<Spot> s_spots;  // this world pass's (effects.cpp)
std::array<std::vector<Spot>, 4> s_queue;
u32 s_next = 0;
aurora::gfx::DrawTypeId s_type = aurora::gfx::InvalidDrawType;

}  // namespace

void set(std::vector<Spot>&& spots) {
    if (spots.size() > kMaxSpots) {  // the strongest
        std::partial_sort(spots.begin(), spots.begin() + kMaxSpots, spots.end(), [](const Spot& a, const Spot& b) {
            return std::abs(a.strength) * a.radius > std::abs(b.strength) * b.radius;
        });
        spots.resize(kMaxSpots);
    }
    s_spots = std::move(spots);
}

void mark() {
    const Haze hz = hazeNow();
    if (s_spots.empty() && !hz.on) return;
    const u32 n = s_next++ & 3;
    s_queue[n] = s_spots;
    s_hazeQueue[n] = hz;
    wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the weather's marker)
    wr32(0xCC008000, 0x7E000000u | kWarpMagic | n);
}

void run(u32 n, const float proj[4]) {
    if (aurora::gfx::is_offscreen()) return;
    if (s_hazeQueue[n & 3].on) hazeRun(s_hazeQueue[n & 3]);
    const std::vector<Spot>& spots = s_queue[n & 3];
    if (spots.empty()) return;
    Payload pl{};
    for (const Spot& s : spots) {
        const float z = -s.pos[2];
        if (!(z > 1.f) || pl.n >= kMaxSpots) continue;
        const float nx = (proj[0] * s.pos[0] - proj[1] * z) / z, ny = (proj[2] * s.pos[1] - proj[3] * z) / z;
        const float nr = s.radius * std::abs(proj[0]) / z;
        if (!std::isfinite(nx) || !std::isfinite(ny) || !(nr > 0.002f) || std::abs(nx) > 1.f + nr || std::abs(ny) > 1.f + nr)
            continue;  // (off screen or too small to see)
        pl.ndc[pl.n][0] = nx, pl.ndc[pl.n][1] = ny, pl.ndc[pl.n][3] = s.strength;
        // (at most 0.6 of the half-width: close to the camera a warp filled the screen)
        pl.ndc[pl.n][2] = s.shape ? -std::min(nr, 0.6f) : std::min(nr, 0.6f);
        pl.n++;
    }
    if (!pl.n) return;
    if (s_type == aurora::gfx::InvalidDrawType) {
        s_type = aurora::gfx::register_draw_type({.label = "warp", .draw = warpDraw});
        logf("effects", "screen warp first used");
    }
    aurora::gfx::ResolvedTargets out;
    if (!aurora::gfx::resolve_pass({.color = true}, out) || !out.color) return;
    pl.snap = out.color.Get();
    wgpuTextureViewAddRef(pl.snap);
    if (!aurora::gfx::push_custom_draw(s_type, &pl, sizeof pl)) {
        wgpuTextureViewRelease(pl.snap);
        static bool s_told = false;
        if (!s_told) s_told = true, logf("effects", "screen warp: Aurora refused the draw");
    }
}

}  // namespace rt::gfx::warp
