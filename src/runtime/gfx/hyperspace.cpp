// Hyperspace exit (hyperspace.h). Game thread: start / cameraStep / mark / run (push the work); render worker
// thread: the two custom draws (the streaks, then the blur and flash).
#include "hyperspace.h"

#include "gx_bridge.h"

#include "../camera_rig.h"
#include "../cheats.h"
#include "../game_addrs.h"
#include "../lua_core.h"
#include "../runtime.h"

#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>

#include "../../../extern/aurora/lib/gx/gx.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <tuple>
#include <unordered_map>

namespace rt::gfx::hyper {
namespace {

constexpr u32 kStreaks = 1500;           // at count 1 (up to 3 times)
// the camera's three views (camera_rig.cpp): drawn, wanted, blended from; +0x24 the eye
constexpr u32 kViews[3] = {0x384, 0x704, 0xA84};

double smooth(double f) { return f * f * (3.0 - 2.0 * f); }
// The arrival's speed at f (0..1): full speed from the flash, held, then a hard brake over the last `brake` share
// (3rd reference clip, 2026-12-18, measured from the planet's growth: fast all the way, then a heavy stop in about the
// last 40 %: "that weighty slow down"). Speed during the brake = (1 - u)^2, u 0..1 through it.
double speedAt(double f, double brake) {
    const double b = std::clamp(brake, 0.05, 1.0), u = std::clamp((f - (1.0 - b)) / b, 0.0, 1.0);
    return (1.0 - u) * (1.0 - u);
}
// the share of the distance covered at f (the integral of speedAt, 0..1)
double arrivedAt(double f, double brake) {
    const double b = std::clamp(brake, 0.05, 1.0), hold = 1.0 - b, all = hold + b / 3.0;
    f = std::clamp(f, 0.0, 1.0);
    if (f <= hold) return f / all;
    const double u = (f - hold) / b;
    return (hold + b * (1.0 - (1.0 - u) * (1.0 - u) * (1.0 - u)) / 3.0) / all;
}

// ---- render worker thread: the streaks ---------------------------------------------------------
struct StreakU {
    float a[4];     // x length (outward from the star, a share of its angle from the travel direction), y strength,
                    // z half width (pixels), w -
    float b[4];     // x 2 / width, y 2 / height (pixels -> NDC), z the clip depth, w brightness
    float c[4];     // x -, y -, z seed, w the background FOV's squeeze
    float col[4];
    float rot[12];  // world -> camera rows (the view being drawn)
    float fwd[4];   // the way you are travelling (world); w the widest star angle from it (radians)
    float proj[16]; // the projection as Aurora's own vertex shaders get it (as stars_draw.cpp)
};
static_assert(sizeof(StreakU) == 192);
// (too big for a draw's inline payload: the game thread fills a slot here, the draw gets its number; the draw runs in
// the same frame, and 8 slots are far more than the frames in flight)
std::array<StreakU, 8> s_streakSlots;
struct StreakPayload {
    u32 slot;
    u32 count;
};
static_assert(sizeof(StreakPayload) <= aurora::gfx::InlineDrawPayloadSize);

const char* const kStreakShader = R"(
struct U { a: vec4f, b: vec4f, c: vec4f, col: vec4f, rot0: vec4f, rot1: vec4f, rot2: vec4f, fwd: vec4f, proj: mat4x4f };
@group(0) @binding(0) var<uniform> u: U;

struct VOut {
    @builtin(position) pos: vec4f,
    @location(0) q: vec2f,   // x 0 the star .. 1 the outer end, y -1..1 across
    @location(1) b: f32,     // the streak's brightness
};

fn hash(x: u32) -> u32 {
    var h = x * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (h >> 22u) ^ h;
}
fn rnd(i: u32, k: u32) -> f32 {
    return f32(hash(i * 16u + k) & 0xFFFFFFu) / 16777216.0;
}
// a world direction -> pixels from the screen's middle (z: 1 in front of the camera, 0 behind)
fn toScreen(d: vec3f) -> vec3f {
    let v = vec3f(dot(u.rot0.xyz, d), dot(u.rot1.xyz, d), dot(u.rot2.xyz, d));
    if (v.z >= -0.02) { return vec3f(0.0, 0.0, 0.0); }
    let p = vec4f(v * 1000.0, 1.0) * u.proj;
    return vec3f(p.xy / p.w / u.b.xy, 1.0);
}

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VOut {
    let i = vi / 6u + u32(u.c.z) * 7919u;
    let k = vi % 6u;
    let t = select(0.0, 1.0, k == 1u || k == 2u || k == 4u);
    let s = select(-1.0, 1.0, k == 2u || k == 4u || k == 5u);
    var out: VOut;
    out.pos = vec4f(0.0, 0.0, 0.0, 1.0);
    out.q = vec2f(t, s);
    out.b = 0.0;
    // (2026-12-15: the streaks are out in the world, not stuck to the screen.) Each star is a fixed direction in
    // the world, round the way you are travelling (u.fwd) out to u.fwd.w; its streak runs on from it, away from the
    // travel direction, and shrinks back into it (a dot, then gone). Turning the camera moves them as the real stars.
    let f = normalize(u.fwd.xyz);
    var side = cross(f, vec3f(0.0, 1.0, 0.0));
    if (dot(side, side) < 1e-4) { side = cross(f, vec3f(1.0, 0.0, 0.0)); }
    let e1 = normalize(side);
    let e2 = cross(f, e1);
    let az = rnd(i, 0u) * 6.2831853;
    let ring = e1 * cos(az) + e2 * sin(az);
    let th = acos(1.0 - rnd(i, 1u) * (1.0 - cos(u.fwd.w)));  // even over the cap
    let len = clamp(u.a.x * (0.3 + 0.9 * rnd(i, 2u)), 0.0, 3.0);
    let th2 = min(th * (1.0 + len), 1.53);
    let a = toScreen(f * cos(th) + ring * sin(th));
    let b = toScreen(f * cos(th2) + ring * sin(th2));
    if (a.z < 0.5 || b.z < 0.5) { return out; }
    // in pixels: the line from the star to its outer end, a little past each end and across for its own width
    let w = u.a.z * (0.7 + 0.6 * rnd(i, 3u));
    var dir = b.xy - a.xy;
    let dl = length(dir);
    dir = select(vec2f(1.0, 0.0), dir / dl, dl > 1e-3);
    let perp = vec2f(-dir.y, dir.x);
    let px = mix(a.xy, b.xy, t) + perp * s * w + dir * (t * 2.0 - 1.0) * w;
    // (spread out by the background FOV's squeeze, which the blur pass undoes)
    out.pos = vec4f(px * u.b.xy * max(u.c.w, 1.0), u.b.z, 1.0);
    out.b = (0.25 + 0.75 * pow(rnd(i, 4u), 2.0)) * u.b.w;
    return out;
}

@fragment
fn fs_main(in: VOut) -> @location(0) vec4f {
    let across = 1.0 - smoothstep(0.35, 1.0, abs(in.q.y));
    let along = mix(1.0, 0.3, in.q.x);             // bright at the star, fading toward the outer end
    let a = across * along * in.b * u.a.y;
    if (a <= 0.002) { discard; }
    return vec4f(u.col.rgb * a, 1.0);
}
)";

struct Pipe {
    wgpu::RenderPipeline pipeline;
    wgpu::BindGroupLayout bgl;
};

void streakDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
                void*) {
    if (size != sizeof(StreakPayload)) return;
    StreakPayload p;
    memcpy(&p, payload, sizeof p);
    if (p.slot >= s_streakSlots.size()) return;
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount || !p.count) return;
    static std::unordered_map<u64, Pipe> pipes;
    Pipe& pp = pipes[layout.key];
    if (!pp.pipeline) {
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kStreakShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "hyperspace streaks"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        const wgpu::BindGroupLayoutEntry entry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
            .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(StreakU)}};
        const wgpu::BindGroupLayoutDescriptor bd{.label = "hyperspace streaks", .entryCount = 1, .entries = &entry};
        pp.bgl = ctx.device.CreateBindGroupLayout(&bd);
        const wgpu::PipelineLayoutDescriptor pld{.label = "hyperspace streaks", .bindGroupLayoutCount = 1, .bindGroupLayouts = &pp.bgl};
        const wgpu::PipelineLayout pl = ctx.device.CreatePipelineLayout(&pld);
        const wgpu::BlendState add{
            .color = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::One, .dstFactor = wgpu::BlendFactor::One},
            .alpha = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::Zero, .dstFactor = wgpu::BlendFactor::One}};
        std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
        for (u32 i = 0; i < layout.colorAttachmentCount; i++) {
            const bool scene = i == aurora::gfx::SceneColorAttachmentIndex;
            targets[i] = {.format = layout.colorAttachments[i].format,
                          .blend = scene ? &add : nullptr,
                          .writeMask = scene ? wgpu::ColorWriteMask::All : wgpu::ColorWriteMask::None};
        }
        const wgpu::FragmentState fs{
            .module = module, .entryPoint = "fs_main", .targetCount = layout.colorAttachmentCount, .targets = targets.data()};
        const wgpu::DepthStencilState ds{
            .format = layout.depthStencilFormat,
            .depthWriteEnabled = false,
            .depthCompare = aurora::gfx::uses_reversed_z() ? wgpu::CompareFunction::GreaterEqual
                                                           : wgpu::CompareFunction::LessEqual};
        const wgpu::RenderPipelineDescriptor rd{
            .label = "hyperspace streaks",
            .layout = pl,
            .vertex = {.module = module, .entryPoint = "vs_main"},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList, .cullMode = wgpu::CullMode::None},
            .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
            .multisample = {.count = layout.sampleCount},
            .fragment = &fs,
        };
        pp.pipeline = ctx.device.CreateRenderPipeline(&rd);
    }
    // the target's size: pixels -> NDC, the aspect, the width (1.5 x width pixels at 1080 lines, never under 1)
    const u32 w = layout.colorAttachments[0].width, h = layout.colorAttachments[0].height;
    if (!w || !h) return;
    StreakU u = s_streakSlots[p.slot];
    u.a[2] = std::max(0.6f, u.a[2] * float(h) / 1080.f);
    u.b[0] = 2.f / float(w), u.b[1] = 2.f / float(h);
    // (its own small buffer each draw, as warp.cpp)
    const wgpu::BufferDescriptor ubd{
        .label = "hyperspace streaks", .usage = wgpu::BufferUsage::Uniform, .size = sizeof u, .mappedAtCreation = true};
    const wgpu::Buffer buf = ctx.device.CreateBuffer(&ubd);
    memcpy(buf.GetMappedRange(0, sizeof u), &u, sizeof u);
    buf.Unmap();
    const wgpu::BindGroupEntry bge{.binding = 0, .buffer = buf, .size = sizeof u};
    const wgpu::BindGroupDescriptor bgd{.label = "hyperspace streaks", .layout = pp.bgl, .entryCount = 1, .entries = &bge};
    pass.SetPipeline(pp.pipeline);
    pass.SetBindGroup(0, ctx.device.CreateBindGroup(&bgd));
    pass.Draw(p.count * 6);
}

// ---- render worker thread: the background FOV, the zoom blur and the flash -------------------------------
// u.a: centre (pixels), blur (share of the way to the centre sampled), sharp (share of the half height kept sharp)
// u.b: flash rgb, amount
// u.c: x squeeze (1 = none), y the depth buffer's value at `keep`, z 1 = reversed depth
const char* const kBlurShader = R"(
struct U { a: vec4f, b: vec4f, c: vec4f };
@group(0) @binding(0) var snap: texture_2d<f32>;
@group(0) @binding(1) var<uniform> u: U;
@group(0) @binding(2) var zsnap: texture_2d<f32>;

// bilinear by hand (the picture's copy may be a format that cannot be filtered; as warp.cpp)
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
// closer to the camera than `keep` (your craft): left alone (only when squeezing: the depth copy is there then)
fn isNear(q: vec2f) -> bool {
    if (u.c.x <= 1.0005) { return false; }
    let ds = vec2f(textureDimensions(zsnap));
    let m = vec2i(ds) - 1;
    let z = textureLoad(zsnap, clamp(vec2i(q * ds / vec2f(textureDimensions(snap))), vec2i(0), m), 0).r;
    return select((z < u.c.y), (z > u.c.y), (u.c.z > 0.5));
}

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], 0.0, 1.0);
}

@fragment
fn fs_main(@builtin(position) p: vec4f) -> @location(0) vec4f {
    let size = vec2f(textureDimensions(snap));
    let mid = 0.5 * size;
    if (isNear(p.xy)) {
        // your craft: as it is (the flash still over it)
        let c = bilinear(p.xy);
        return vec4f(mix(c.rgb, u.b.rgb, clamp(u.b.w, 0.0, 1.0)), c.a);
    }
    // the background FOV: this pixel shows what is squeeze times farther from the middle (past the craft: a little
    // farther out still, so the craft is not copied into the background)
    var src = p.xy;
    if (u.c.x > 1.0005) {
        for (var t = 0; t < 6; t++) {
            src = mid + (p.xy - mid) * u.c.x * (1.0 + 0.15 * f32(t));
            if (!isNear(src)) { break; }
        }
    }
    let d = src - u.a.xy;
    let rn = length(p.xy - u.a.xy) / (0.5 * size.y);   // half screen heights from the centre (on the screen)
    let k = u.a.z * smoothstep(u.a.w, u.a.w + 0.9, rn);
    var c = vec4f(0.0);
    if (k > 0.002) {
        // samples back toward the centre: the far edge smears along its line (a zoom), the middle stays sharp; the
        // craft's pixels are skipped
        var wsum = 0.0;
        for (var j = 0; j < 12; j++) {
            let f = f32(j) / 11.0;
            let q = src - d * (k * f * 0.35);
            if (j > 0 && isNear(q)) { continue; }
            c += bilinear(q);
            wsum += 1.0;
        }
        c = c / max(wsum, 1.0);
    } else {
        c = bilinear(src);
    }
    // past the screen's edge there is no picture: the edge smeared outward, darkening
    let past = max(abs(src.x - mid.x) / mid.x, abs(src.y - mid.y) / mid.y);
    c = vec4f(c.rgb * (1.0 - 0.85 * smoothstep(1.0, 1.6, past)), c.a);
    let rgb = mix(c.rgb, u.b.rgb, clamp(u.b.w, 0.0, 1.0));
    return vec4f(rgb, c.a);
}
)";

struct BlurPayload {
    WGPUTextureView snap;   // the picture so far (a reference held for the draw)
    WGPUTextureView depth;  // its depth (a reference held; the picture again when not squeezing)
    float u[12];            // centre NDC x, y, blur, sharp; flash r, g, b, amount; squeeze, keep depth, reversed, -
};
static_assert(sizeof(BlurPayload) <= 128);

void blurDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size, void*) {
    if (size != sizeof(BlurPayload)) return;
    BlurPayload pl;
    memcpy(&pl, payload, sizeof pl);
    const wgpu::TextureView snap = wgpu::TextureView::Acquire(pl.snap);
    const wgpu::TextureView depth = wgpu::TextureView::Acquire(pl.depth);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount || !snap || !depth) return;
    static wgpu::BindGroupLayout bgl;
    static std::unordered_map<u64, wgpu::RenderPipeline> pipes;
    if (!bgl) {
        const wgpu::BindGroupLayoutEntry e[3] = {
            {.binding = 0,
             .visibility = wgpu::ShaderStage::Fragment,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat,
                         .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 1,
             .visibility = wgpu::ShaderStage::Fragment,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = 48}},
            {.binding = 2,
             .visibility = wgpu::ShaderStage::Fragment,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat,
                         .viewDimension = wgpu::TextureViewDimension::e2D}},
        };
        const wgpu::BindGroupLayoutDescriptor bd{.label = "hyperspace blur", .entryCount = 3, .entries = e};
        bgl = ctx.device.CreateBindGroupLayout(&bd);
    }
    wgpu::RenderPipeline& pipe = pipes[layout.key];
    if (!pipe) {
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kBlurShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "hyperspace blur"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        const wgpu::PipelineLayoutDescriptor pld{.label = "hyperspace blur", .bindGroupLayoutCount = 1, .bindGroupLayouts = &bgl};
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
            .label = "hyperspace blur",
            .layout = ctx.device.CreatePipelineLayout(&pld),
            .vertex = {.module = module, .entryPoint = "vs_main"},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList},
            .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
            .multisample = {.count = layout.sampleCount},
            .fragment = &fs,
        };
        pipe = ctx.device.CreateRenderPipeline(&rd);
    }
    const u32 w = layout.colorAttachments[0].width, h = layout.colorAttachments[0].height;
    float u[12] = {(pl.u[0] * 0.5f + 0.5f) * float(w), (0.5f - pl.u[1] * 0.5f) * float(h), pl.u[2], pl.u[3],
                   pl.u[4], pl.u[5], pl.u[6], pl.u[7], pl.u[8], pl.u[9], pl.u[10], 0.f};
    // (its own small buffer each draw, as warp.cpp)
    const wgpu::BufferDescriptor ubd{
        .label = "hyperspace blur", .usage = wgpu::BufferUsage::Uniform, .size = sizeof u, .mappedAtCreation = true};
    const wgpu::Buffer buf = ctx.device.CreateBuffer(&ubd);
    memcpy(buf.GetMappedRange(0, sizeof u), u, sizeof u);
    buf.Unmap();
    const wgpu::BindGroupEntry e[3] = {{.binding = 0, .textureView = snap},
                                       {.binding = 1, .buffer = buf, .size = sizeof u},
                                       {.binding = 2, .textureView = depth}};
    const wgpu::BindGroupDescriptor bgd{.label = "hyperspace blur", .layout = bgl, .entryCount = 3, .entries = e};
    pass.SetPipeline(pipe);
    pass.SetBindGroup(0, ctx.device.CreateBindGroup(&bgd));
    pass.SetViewport(0.f, 0.f, float(w), float(h), 0.f, 1.f);
    pass.SetScissorRect(0, 0, w, h);
    pass.Draw(3);
}

// ---- render worker thread: the tunnel ---------------------------------------------------------------
// A full-screen quad at the depth of Exit.keep (only what is farther is covered). Polar round the centre, after the second
// reference clip (2026-12-18, "the tunnel speed effect"): a deep navy sky, wide soft white beams with dark gaps between
// them coming straight out of a lumpy, flickering white core, broken up along their length and rushing outward (a
// log-radius depth coordinate scrolled by time, so they speed up toward the edges like a real tunnel), paling only near
// the end. (Earlier tries: walls with dashes, then a slow swirl; both replaced.)
struct TunnelU {
    float a[4];    // centre (pixels) x, y, half height (pixels), the quad's depth (filled by the draw except depth)
    float b[4];    // x seconds, y turn (turns), z flow speed, w white-out (0..1)
    float col[4];  // wall colour, w alpha (fade in)
    float c[4];    // x beam brightness (1), y seed, z 0..1 through the tunnel, w the rays' curl
};
static_assert(sizeof(TunnelU) == 64);
struct TunnelPayload {
    TunnelU u;
    float centre[2];  // NDC (the draw turns it into pixels)
};
static_assert(sizeof(TunnelPayload) <= aurora::gfx::InlineDrawPayloadSize);

const char* const kTunnelShader = R"(
struct U { a: vec4f, b: vec4f, col: vec4f, c: vec4f };
@group(0) @binding(0) var<uniform> u: U;

fn hash(x: u32) -> u32 {
    var h = x * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (h >> 22u) ^ h;
}
fn rnd(i: u32, k: u32) -> f32 {
    return f32(hash(i * 16u + k) & 0xFFFFFFu) / 16777216.0;
}
// value noise round the tunnel: x wraps every n cells
fn cellv(x: i32, y: i32, n: i32, k: u32) -> f32 {
    let xi = u32(((x % n) + n) % n);
    return rnd(xi * 7919u + u32(y & 0xFFFF) * 104729u, k);
}
fn wnoise(p: vec2f, n: i32, k: u32) -> f32 {
    let i = vec2i(floor(p));
    let f = fract(p);
    let s = f * f * (3.0 - 2.0 * f);
    let a = mix(cellv(i.x, i.y, n, k), cellv(i.x + 1, i.y, n, k), s.x);
    let b = mix(cellv(i.x, i.y + 1, n, k), cellv(i.x + 1, i.y + 1, n, k), s.x);
    return mix(a, b, s.y);
}

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], u.a.w, 1.0);
}

@fragment
fn fs_main(@builtin(position) pos: vec4f) -> @location(0) vec4f {
    // (the second reference clip, 2026-12-18)
    let d = (pos.xy - u.a.xy) / u.a.z;          // half screen heights from the centre
    let r = length(d) + 0.0001;
    let tf = clamp(u.c.z, 0.0, 1.0);
    let seed = u32(u.c.y);
    let lr = log(max(r, 0.03));
    // round the middle (0..1), turning (u.b.y), optionally curling with distance (u.c.w; 0 = straight as the clip)
    let ang = fract(atan2(d.y, d.x) / 6.2831853 + 0.5 + u.b.y + u.c.w * lr);
    // depth into the tunnel: scrolled by time so everything streams outward (u.b.z flow speed)
    let z = lr * 2.2 - u.b.x * u.b.z * 9.5;  // (2026-12-18: "way faster")
    // the beams: wide ones, narrower ones, fine ones; each only slowly changing along its length
    let n1 = wnoise(vec2f(ang * 12.0, z * 0.12), 12, 1u + seed);
    let n2 = wnoise(vec2f(ang * 26.0, z * 0.25 + 5.0), 26, 2u + seed);
    let n3 = wnoise(vec2f(ang * 53.0, z * 0.9 + 9.0), 53, 3u + seed);
    var rays = 1.1 * pow(smoothstep(0.3, 0.95, n1), 1.5) + 0.55 * pow(smoothstep(0.4, 1.0, n2), 1.5) + 0.2 * pow(n3, 4.1);
    // broken up along their length (the rushing streaks) and finely striated
    let s1 = wnoise(vec2f(ang * 60.0, z * 1.6 + 3.0), 60, 4u + seed);
    let s2 = wnoise(vec2f(ang * 140.0, z * 0.4 + 2.0), 140, 5u + seed);
    rays = rays * (0.65 + 0.55 * s1) * (0.8 + 0.35 * s2);
    // melt into the core, strongest near it, dim toward the screen's edges (2026-12-18: darker at the sides); brighter as it goes on
    rays = rays * smoothstep(0.0, 0.08, r) * (0.35 + 1.5 * exp(-r * 2.2)) * (1.0 + 0.6 * tf) * 0.7 * u.c.x;
    // the sky: deep navy at the edges, a little lighter toward the core, paling late (before the white-out)
    let c = u.col.rgb;
    let deep = c * vec3f(0.45, 0.42, 0.42);
    let light = c * vec3f(0.62, 0.58, 0.5) + vec3f(0.03);
    var col = mix(light, deep, smoothstep(0.0, 1.1, r));
    col = mix(col, vec3f(0.78, 0.84, 0.95), tf * tf * tf * 0.75);
    col = col + vec3f(0.62, 0.68, 0.78) * rays;
    // the core: a lumpy, flickering white cloud
    let cn = wnoise(vec2f(ang * 9.0, u.b.x * 22.0), 9, 7u + seed);
    let cn2 = wnoise(vec2f(ang * 17.0 + 3.0, u.b.x * 9.0 + lr * 3.0), 17, 8u + seed);
    let rr = r / (0.55 + 0.5 * cn + 0.35 * cn2);
    let star = exp(-rr * rr * 55.0) + exp(-rr * 5.5) * 0.25;
    col = col + vec3f(0.95, 0.97, 1.0) * star;
    col = min(col, vec3f(1.0));
    col = mix(col, vec3f(1.0), clamp(u.b.w, 0.0, 1.0));
    return vec4f(col, clamp(u.col.a, 0.0, 1.0));
}
)";

void tunnelDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
                void*) {
    if (size != sizeof(TunnelPayload)) return;
    TunnelPayload p;
    memcpy(&p, payload, sizeof p);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount) return;
    static std::unordered_map<u64, Pipe> pipes;
    Pipe& pp = pipes[layout.key];
    if (!pp.pipeline) {
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kTunnelShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "hyperspace tunnel"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        const wgpu::BindGroupLayoutEntry entry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
            .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(TunnelU)}};
        const wgpu::BindGroupLayoutDescriptor bd{.label = "hyperspace tunnel", .entryCount = 1, .entries = &entry};
        pp.bgl = ctx.device.CreateBindGroupLayout(&bd);
        const wgpu::PipelineLayoutDescriptor pld{.label = "hyperspace tunnel", .bindGroupLayoutCount = 1, .bindGroupLayouts = &pp.bgl};
        const wgpu::PipelineLayout pl = ctx.device.CreatePipelineLayout(&pld);
        const wgpu::BlendState over{
            .color = {.operation = wgpu::BlendOperation::Add,
                      .srcFactor = wgpu::BlendFactor::SrcAlpha,
                      .dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha},
            .alpha = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::Zero, .dstFactor = wgpu::BlendFactor::One}};
        std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
        for (u32 i = 0; i < layout.colorAttachmentCount; i++) {
            const bool scene = i == aurora::gfx::SceneColorAttachmentIndex;
            targets[i] = {.format = layout.colorAttachments[i].format,
                          .blend = scene ? &over : nullptr,
                          .writeMask = scene ? wgpu::ColorWriteMask::All : wgpu::ColorWriteMask::None};
        }
        const wgpu::FragmentState fs{
            .module = module, .entryPoint = "fs_main", .targetCount = layout.colorAttachmentCount, .targets = targets.data()};
        // only where what is there already is farther than the quad (your craft stays in front)
        const wgpu::DepthStencilState ds{
            .format = layout.depthStencilFormat,
            .depthWriteEnabled = false,
            .depthCompare = aurora::gfx::uses_reversed_z() ? wgpu::CompareFunction::GreaterEqual
                                                           : wgpu::CompareFunction::LessEqual};
        const wgpu::RenderPipelineDescriptor rd{
            .label = "hyperspace tunnel",
            .layout = pl,
            .vertex = {.module = module, .entryPoint = "vs_main"},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList, .cullMode = wgpu::CullMode::None},
            .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
            .multisample = {.count = layout.sampleCount},
            .fragment = &fs,
        };
        pp.pipeline = ctx.device.CreateRenderPipeline(&rd);
    }
    const u32 w = layout.colorAttachments[0].width, h = layout.colorAttachments[0].height;
    if (!w || !h) return;
    TunnelU u = p.u;
    u.a[0] = (p.centre[0] * 0.5f + 0.5f) * float(w), u.a[1] = (0.5f - p.centre[1] * 0.5f) * float(h);
    u.a[2] = 0.5f * float(h);
    const wgpu::BufferDescriptor ubd{
        .label = "hyperspace tunnel", .usage = wgpu::BufferUsage::Uniform, .size = sizeof u, .mappedAtCreation = true};
    const wgpu::Buffer buf = ctx.device.CreateBuffer(&ubd);
    memcpy(buf.GetMappedRange(0, sizeof u), &u, sizeof u);
    buf.Unmap();
    const wgpu::BindGroupEntry bge{.binding = 0, .buffer = buf, .size = sizeof u};
    const wgpu::BindGroupDescriptor bgd{.label = "hyperspace tunnel", .layout = pp.bgl, .entryCount = 1, .entries = &bge};
    pass.SetPipeline(pp.pipeline);
    pass.SetBindGroup(0, ctx.device.CreateBindGroup(&bgd));
    pass.SetViewport(0.f, 0.f, float(w), float(h), 0.f, 1.f);
    pass.SetScissorRect(0, 0, w, h);
    pass.Draw(3);
}

// ---- game thread -------------------------------------------------------------------------------------
struct Look {
    float streak = 0, streakAlpha = 0, blur = 0, flash = 0;
    float squeeze = 1;    // (background FOV) the picture beyond `keep` shrunk toward the middle by 1 / squeeze
    bool viewOk = false;  // (the streaks) the view being drawn: world -> camera rows, and the way you are travelling
    float rot[9] = {}, fwd[3] = {0.f, 0.f, 1.f};
    bool tunnel = false;  // the tunnel (before the exit)
    float tunnelSecs = 0, tunnelTurn = 0, tunnelWhite = 0, tunnelAlpha = 0, tunnelFrac = 0;
    Exit e;
};

bool s_on = false;
Exit s_exit;
double s_t = 0.0;          // seconds into the exit (the camera clock)
u32 s_craft = 0;           // the craft it started with (another one: the mission changed, it stops)
bool s_jumped = false;     // (distance mode) the jump back is done
float s_dir[3] = {};       // (distance mode) the way it arrives (the craft's nose at the start)
bool s_boundsOff = false;  // we switched the no_bounds cheat on (put back at the end)
bool s_tunnel = false;     // the tunnel is playing (the exit after it)
double s_tt = 0.0;         // seconds into the tunnel
float s_hold[3] = {};      // (tunnel) where the craft is held
// (the exit) the chase camera's eye and turn in the craft's own axes when the exit began: the camera is pinned there after each
// camera update until the exit ends (2026-12-18: the camera flung far back and had to catch up; the game's chase
// eye rides a lagging handle that our carry cannot move)
float s_camLocal[3] = {};
float s_camVecLocal[3][3] = {};  // its left, up, forward in the craft's axes
bool s_camOk = false;
constexpr double kCamRelease = 0.4;  // after the exit, the pin let go over this long (seconds)
double s_camRelease = 0.0;  // seconds of it left
double s_ownFov = 60.0;    // the camera's own FOV (its drawn view, read each camera update)
float s_seed = 0;
std::array<Look, 4> s_queue;
u32 s_streakNext = 0;
u32 s_next = 0;
aurora::gfx::DrawTypeId s_streakType = aurora::gfx::InvalidDrawType, s_blurType = aurora::gfx::InvalidDrawType,
                        s_tunnelType = aurora::gfx::InvalidDrawType;

Look lookNow() {
    Look l;
    l.e = s_exit;
    if (s_tunnel) {
        // the tunnel: fades in over 0.15 s, the rays brightening all through, a white-out at the end (the last 12 %
        // behind your craft, the last 7 % over everything too: the exit's flash takes over from there)
        const double tf = std::clamp(s_tt / std::max(s_exit.tunnel, 0.05), 0.0, 1.0);
        auto ramp = [](double a, double b, double x) { return smooth(std::clamp((x - a) / (b - a), 0.0, 1.0)); };
        l.tunnel = true;
        l.tunnelSecs = float(std::fmod(s_tt, 1000.0));
        l.tunnelTurn = float(std::fmod(s_exit.tunnelSpin * s_tt, 1.0));
        l.tunnelAlpha = float(ramp(0.0, 1.0, s_tt / 0.15));
        l.tunnelFrac = float(tf);
        l.tunnelWhite = float(ramp(0.88, 1.0, tf));
        l.flash = float(std::clamp(s_exit.flash, 0.0, 1.0) * ramp(0.93, 1.0, tf));
        return l;
    }
    const double f = std::clamp(s_t / std::max(s_exit.secs, 0.05), 0.0, 1.0);
    // the streaks shrink evenly to dots (3rd reference clip, 2026-12-18), the dots fading over the last 15 %
    l.streak = float(std::clamp(s_exit.streaks, 0.0, 3.0) * (1.0 - f));  // (3rd clip: they shorten evenly all the way)
    l.streakAlpha = float(std::clamp(s_exit.brightness, 0.0, 4.0) * (1.0 - std::clamp((f - 0.85) / 0.15, 0.0, 1.0)));
    if (s_exit.streaks <= 0.0) l.streakAlpha = 0;
    l.blur = float(std::clamp(s_exit.blur, 0.0, 1.0) * (1.0 - smooth(f)));
    // the background FOV: as camrig's kick (eased in and out, in tan space), as a scale of the picture
    if (!s_exit.fovReal && s_exit.fov > 0 && s_ownFov > 1.0 && s_ownFov < 170.0) {
        constexpr double kRad = 3.14159265358979 / 180.0;
        const double wide = std::clamp(s_exit.fov, 20.0, 150.0);
        if (wide > s_ownFov)
            l.squeeze = float(std::exp((std::log(std::tan(wide * kRad * 0.5)) - std::log(std::tan(s_ownFov * kRad * 0.5))) *
                                       (1.0 - smooth(f))));
    }
    const double ff = s_exit.flashSecs > 0 ? std::clamp(s_t / s_exit.flashSecs, 0.0, 1.0) : 1.0;
    l.flash = float(std::clamp(s_exit.flash, 0.0, 1.0) * (1.0 - ff) * (1.0 - ff));
    return l;
}

void boundsBack() {
    if (s_boundsOff) cheats::set("no_bounds", 0, "hyperspace exit");
    s_boundsOff = false;
}

// the exit itself (at once, or when the tunnel ends)
void beginExit() {
    const Exit& e = s_exit;
    s_tunnel = false;
    s_t = 0.0;
    s_jumped = false;
    s_camOk = false;
    // the way you are travelling (the craft's nose now): the streaks run out of it, the far-away arrival comes along it
    s_dir[0] = s_dir[1] = s_dir[2] = 0.f;
    if (guestPtr(s_craft)) {
        float fwd[3];
        for (int i = 0; i < 3; i++) fwd[i] = bflt(rd32(s_craft + 0x84 + 0x18 + u32(i) * 4));
        const float l = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
        if (l > 0.5f && l < 2.f)
            for (int i = 0; i < 3; i++) s_dir[i] = fwd[i] / l;
    }
    boundsBack();
    if (e.distance > 0 && cheats::get("no_bounds") == 0) s_boundsOff = cheats::set("no_bounds", 1, "hyperspace exit");
    if (e.fov > 0 && e.fovReal) camrig::fovKick(std::clamp(e.fov, 20.0, 150.0), std::max(e.secs, 0.05));
    logf("hyperspace", "exit: %.2f s (brake %.2f), fov %.0f%s, streaks %.2f, blur %.2f, flash %.2f, speed %.0f, distance %.0f", e.secs, e.brake, e.fov,
         e.fovReal ? " (real)" : " (background)", e.streaks, e.blur, e.flash, e.speed, e.distance);
}

}  // namespace

void start(const Exit& e) {
    if (s_on && !s_tunnel) camrig::fovKick(0.0, 0.0);
    boundsBack();
    s_exit = e;
    s_on = true;
    s_craft = rd32(gaddr::kPlayer);  // (the player's craft)
    s_seed = float((u32(s_seed) + 1) & 255);
    if (e.tunnel > 0) {
        s_tunnel = true;
        s_tt = 0.0;
        for (int i = 0; i < 3; i++) s_hold[i] = guestPtr(s_craft) ? bflt(rd32(s_craft + 0x84 + 0x24 + u32(i) * 4)) : 0.f;
        logf("hyperspace", "tunnel: %.2f s, spin %.2f, flow %.2f, keep %.0f", e.tunnel, e.tunnelSpin, e.tunnelSpeed, e.keep);
        return;
    }
    beginExit();
}

void stop() {
    if (s_on && !s_tunnel) camrig::fovKick(0.0, 0.0);
    s_on = false;
    s_camRelease = 0.0;
    s_tunnel = false;
    boundsBack();
}

bool playing() { return s_on; }
bool inTunnel() { return s_on && s_tunnel; }
double progress() {
    if (!s_on) return 1.0;
    const double tunnel = std::max(s_exit.tunnel, 0.0), total = tunnel + std::max(s_exit.secs, 0.05);
    return std::clamp((s_tunnel ? s_tt : tunnel + s_t) / total, 0.0, 1.0);
}

void cameraStep(u32 cam, double dt, bool rigHolds) {
    if (!s_on) {
        if (s_camRelease > 0.0 && std::isfinite(dt) && dt > 0.0) s_camRelease -= std::min(dt, 0.25);
        return;
    }
    const u32 craft = rd32(gaddr::kPlayer);
    if (craft != s_craft) {  // (the mission ended or changed)
        stop();
        return;
    }
    if (!(dt > 0.0) || dt > 0.25) return;
    if (guestPtr(cam)) {
        const float own = bflt(rd32(cam + kViews[0] + 0x270));
        if (std::isfinite(own) && own > 1.f && own < 170.f) s_ownFov = own;
    }
    auto move = [](u32 a, const float d[3]) {
        for (int i = 0; i < 3; i++) {
            const float now = bflt(rd32(a + u32(i) * 4));
            if (std::isfinite(now)) wr32(a + u32(i) * 4, fbits(now + d[i]));
        }
    };
    // the craft, and the chase camera with it (it would lag far behind at this speed; not a view of ours)
    auto carry = [&](const float d[3]) {
        move(craft + 0x84 + 0x24, d);
        if (!rigHolds && guestPtr(cam))
            for (const u32 view : kViews) move(cam + view + 0x24, d);
    };
    if (s_tunnel) {
        // the tunnel: the craft held where it was ("ship can remain stationary in the warp tunnel effect"), then
        // the exit
        s_tt += dt;
        if (guestPtr(craft) && rd32(craft + 0x370) == 0) {
            float d[3];
            for (int i = 0; i < 3; i++) d[i] = s_hold[i] - bflt(rd32(craft + 0x84 + 0x24 + u32(i) * 4));
            if (std::isfinite(d[0]) && std::isfinite(d[1]) && std::isfinite(d[2])) carry(d);
        }
        if (s_tt >= s_exit.tunnel) beginExit();
        return;
    }
    const double total = std::max(s_exit.secs, 0.05);
    const double f0 = std::clamp(s_t / total, 0.0, 1.0);
    s_t += dt;
    const double f1 = std::clamp(s_t / total, 0.0, 1.0);
    if (s_t >= std::max(total, s_exit.flashSecs)) {
        s_on = false;
        s_camRelease = s_camOk ? kCamRelease : 0.0;
        boundsBack();
    }
    if (!guestPtr(craft) || rd32(craft + 0x370) != 0) return;  // (flying only: state 0)
    if (!s_camOk && !rigHolds && guestPtr(cam)) {
        // where the chase camera sits on the craft (before any jump or push): kept by cameraAfter
        float axis[3][3], o[3];
        bool ok = true;
        for (int a = 0; a < 3; a++)
            for (int i = 0; i < 3; i++) axis[a][i] = bflt(rd32(craft + 0x84 + u32(a) * 0xC + u32(i) * 4));
        for (int i = 0; i < 3; i++)
            o[i] = bflt(rd32(cam + kViews[0] + 0x24 + u32(i) * 4)) - bflt(rd32(craft + 0x84 + 0x24 + u32(i) * 4));
        for (int a = 0; a < 3; a++) {
            s_camLocal[a] = axis[a][0] * o[0] + axis[a][1] * o[1] + axis[a][2] * o[2];
            ok = ok && std::isfinite(s_camLocal[a]) && std::fabs(s_camLocal[a]) < 5000.f;
        }
        for (int k = 0; k < 3 && ok; k++) {
            float vv[3];
            for (int i = 0; i < 3; i++) vv[i] = bflt(rd32(cam + kViews[0] + u32(k) * 0xC + u32(i) * 4));
            for (int a = 0; a < 3; a++) {
                s_camVecLocal[k][a] = axis[a][0] * vv[0] + axis[a][1] * vv[1] + axis[a][2] * vv[2];
                ok = ok && std::isfinite(s_camVecLocal[k][a]);
            }
        }
        s_camOk = ok;
        logf("hyperspace", "chase camera pinned at %.1f %.1f %.1f (craft axes)%s", s_camLocal[0], s_camLocal[1], s_camLocal[2],
             ok ? "" : " - not usable, left to the game");
    }
    if (s_exit.distance > 0) {
        // arrive from far away: jump back along the nose once, then cover the distance (fast, settling hard at the end)
        if (!s_jumped) {
            float fwd[3];
            for (int i = 0; i < 3; i++) fwd[i] = bflt(rd32(craft + 0x84 + 0x18 + u32(i) * 4));
            const float l = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
            if (!(l > 0.5f && l < 2.f)) return;
            for (int i = 0; i < 3; i++) s_dir[i] = fwd[i] / l;
            const float back[3] = {float(-s_dir[0] * s_exit.distance), float(-s_dir[1] * s_exit.distance),
                                   float(-s_dir[2] * s_exit.distance)};
            carry(back);
            s_jumped = true;
        }
        const double step = std::clamp(s_exit.distance, 0.0, 100000.0) * (arrivedAt(f1, s_exit.brake) - arrivedAt(f0, s_exit.brake));
        if (!(step > 0.0)) return;
        const float d[3] = {float(s_dir[0] * step), float(s_dir[1] * step), float(s_dir[2] * step)};
        carry(d);
        return;
    }
    // the speed: held, then down to nothing at the end (speedAt); this frame's share of its distance
    const double v = std::clamp(s_exit.speed, 0.0, 20000.0) * 0.5 * (speedAt(f0, s_exit.brake) + speedAt(f1, s_exit.brake));
    const double step = v * dt;
    if (!(step > 0.01)) return;
    float fwd[3];
    for (int i = 0; i < 3; i++) fwd[i] = bflt(rd32(craft + 0x84 + 0x18 + u32(i) * 4));
    const float l = std::sqrt(fwd[0] * fwd[0] + fwd[1] * fwd[1] + fwd[2] * fwd[2]);
    if (!(l > 0.5f && l < 2.f)) return;
    const float d[3] = {float(fwd[0] / l * step), float(fwd[1] / l * step), float(fwd[2] / l * step)};
    carry(d);
}

void cameraAfter(u32 cam, bool rigHolds) {
    if (s_tunnel || !s_camOk || rigHolds || !guestPtr(cam)) return;
    if (!s_on && !(s_camRelease > 0.0)) return;
    // full pin through the exit, then let go smoothly (the game's own chase camera takes over)
    const float w = s_on ? 1.f : float(smooth(std::clamp(s_camRelease / kCamRelease, 0.0, 1.0)));
    const u32 craft = rd32(gaddr::kPlayer);
    if (craft != s_craft || !guestPtr(craft) || rd32(craft + 0x370) != 0) return;
    // the craft's axes (rows at +0x84, 12 bytes apart) and position
    float ax[3][3], pos[3];
    for (int a = 0; a < 3; a++)
        for (int i = 0; i < 3; i++) ax[a][i] = bflt(rd32(craft + 0x84 + u32(a) * 0xC + u32(i) * 4));
    for (int i = 0; i < 3; i++) pos[i] = bflt(rd32(craft + 0x84 + 0x24 + u32(i) * 4));
    auto toWorld = [&](const float l[3], float out[3]) {
        for (int i = 0; i < 3; i++) out[i] = l[0] * ax[0][i] + l[1] * ax[1][i] + l[2] * ax[2][i];
    };
    float want[3], wantVec[3][3];
    toWorld(s_camLocal, want);
    for (int i = 0; i < 3; i++) want[i] += pos[i];
    for (int k = 0; k < 3; k++) toWorld(s_camVecLocal[k], wantVec[k]);
    for (int i = 0; i < 3; i++)
        if (!std::isfinite(want[i]) || !std::isfinite(wantVec[0][i]) || !std::isfinite(wantVec[1][i]) || !std::isfinite(wantVec[2][i]))
            return;
    static bool s_warned = false;
    for (const u32 view : kViews) {
        const u32 v = cam + view;
        // the view as the game left it: vectors (left, up, forward) and eye
        float vec[3][3], eye[3];
        bool fin = true;
        for (int k = 0; k < 3; k++)
            for (int i = 0; i < 3; i++) vec[k][i] = bflt(rd32(v + u32(k) * 0xC + u32(i) * 4)), fin = fin && std::isfinite(vec[k][i]);
        for (int i = 0; i < 3; i++) eye[i] = bflt(rd32(v + 0x24 + u32(i) * 4)), fin = fin && std::isfinite(eye[i]);
        if (!fin) continue;
        // the matrices CameraViewUpdate built (3 rows 16 bytes apart, translation in the 4th column): camera -> world
        // (+0x44, translation = the eye) and world -> camera (+0x74). Only touched when +0x44 really holds the old eye
        // (the layout we expect); else nothing is changed.
        bool layout = true;
        for (int r = 0; r < 3; r++) layout = layout && std::fabs(bflt(rd32(v + 0x44 + u32(r) * 16 + 12)) - eye[r]) < 0.5f;
        if (!layout) {
            if (!s_warned) logf("hyperspace", "camera view matrices not as expected; camera left to the game");
            s_warned = true;
            continue;
        }
        // the new pose: the pinned one, blended with the game's while letting go (vectors renormalised)
        float nv[3][3], ne[3];
        for (int i = 0; i < 3; i++) ne[i] = eye[i] + (want[i] - eye[i]) * w;
        for (int k = 0; k < 3; k++) {
            float l = 0.f;
            for (int i = 0; i < 3; i++) nv[k][i] = vec[k][i] + (wantVec[k][i] - vec[k][i]) * w, l += nv[k][i] * nv[k][i];
            l = std::sqrt(l);
            if (!(l > 0.01f)) return;
            for (int i = 0; i < 3; i++) nv[k][i] /= l;
        }
        // the world turn from the game's pose to ours: Q = new * old^T (both bases as columns)
        float q[3][3];
        for (int r = 0; r < 3; r++)
            for (int c2 = 0; c2 < 3; c2++) q[r][c2] = nv[0][r] * vec[0][c2] + nv[1][r] * vec[1][c2] + nv[2][r] * vec[2][c2];
        float m44[3][3], m74[3][3];
        for (int r = 0; r < 3; r++)
            for (int c2 = 0; c2 < 3; c2++) {
                m44[r][c2] = bflt(rd32(v + 0x44 + u32(r) * 16 + u32(c2) * 4));
                m74[r][c2] = bflt(rd32(v + 0x74 + u32(r) * 16 + u32(c2) * 4));
            }
        float n44[3][3], n74[3][3];
        for (int r = 0; r < 3; r++)
            for (int c2 = 0; c2 < 3; c2++) {
                n44[r][c2] = q[r][0] * m44[0][c2] + q[r][1] * m44[1][c2] + q[r][2] * m44[2][c2];  // Q * R
                n74[r][c2] = m74[r][0] * q[c2][0] + m74[r][1] * q[c2][1] + m74[r][2] * q[c2][2];  // R^T * Q^T
            }
        for (int k = 0; k < 3; k++)
            for (int i = 0; i < 3; i++) wr32(v + u32(k) * 0xC + u32(i) * 4, fbits(nv[k][i]));
        for (int i = 0; i < 3; i++) wr32(v + 0x24 + u32(i) * 4, fbits(ne[i]));
        for (int r = 0; r < 3; r++) {
            for (int c2 = 0; c2 < 3; c2++) {
                wr32(v + 0x44 + u32(r) * 16 + u32(c2) * 4, fbits(n44[r][c2]));
                wr32(v + 0x74 + u32(r) * 16 + u32(c2) * 4, fbits(n74[r][c2]));
            }
            wr32(v + 0x44 + u32(r) * 16 + 12, fbits(ne[r]));
            wr32(v + 0x74 + u32(r) * 16 + 12, fbits(-(n74[r][0] * ne[0] + n74[r][1] * ne[1] + n74[r][2] * ne[2])));
        }
    }
}

void mark() {
    if (!s_on) return;
    const u32 n = s_next++ & 3;
    Look l = lookNow();
    // the view being drawn and the travel direction, for the streaks out in the world
    const u32 view = rd32(gaddr::kViewPtr);  // (the view being drawn: rotation rows +0x74, 16 apart)
    const float fl = std::sqrt(s_dir[0] * s_dir[0] + s_dir[1] * s_dir[1] + s_dir[2] * s_dir[2]);
    if (guestPtr(view) && fl > 0.5f) {
        l.viewOk = true;
        for (u32 r = 0; r < 3; r++)
            for (u32 c = 0; c < 3; c++) {
                l.rot[r * 3 + c] = bflt(rd32(view + 0x74 + r * 16 + c * 4));
                if (!std::isfinite(l.rot[r * 3 + c])) l.viewOk = false;
            }
        for (int i = 0; i < 3; i++) l.fwd[i] = s_dir[i] / fl;
    }
    s_queue[n] = l;
    wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the weather's marker)
    wr32(0xCC008000, 0x7E000000u | kHyperMagic | n);
}

void run(u32 n) {
    const Look& l = s_queue[n & 3];
    if (aurora::gfx::is_offscreen()) return;
    const auto& gx = aurora::gx::g_gxState;
    if (gx.projType != GX_PERSPECTIVE) return;
    const auto& vp = gx.logicalViewport;
    // the depth of a point `keep` ahead of the eye: through the projection as Aurora's own vertex shaders get it (as
    // stars_draw.cpp; keepNdc), and as the depth buffer holds it (keepBuf: the viewport's depth range applied; the
    // tunnel quad and the blur pass's depth test both use this one)
    float keepNdc, keepBuf;
    {
        auto proj = gx.proj;
        if constexpr (aurora::gx::UseReversedZ) proj.m2 = proj.m2 * aurora::Vec4<float>{-1.f, -1.f, -1.f, -1.f};
        else proj.m2 = proj.m2 + proj.m3;
        const float keep = float(std::clamp(l.e.keep, 1.0, 100000.0));
        const float zc = -keep * proj[2][2] + proj[2][3], wc = -keep * proj[3][2] + proj[3][3];
        keepNdc = wc > 1e-6f && std::isfinite(zc / wc) ? std::clamp(zc / wc, 0.f, 1.f) : (aurora::gx::UseReversedZ ? 0.f : 1.f);
        const float off = aurora::gx::UseReversedZ ? 1.f - vp.zfar : vp.znear, range = vp.zfar - vp.znear;
        keepBuf = off + range * keepNdc;
    }
    // 0) the tunnel, over everything farther than keep
    if (l.tunnel && l.tunnelAlpha > 0.002f) {
        if (s_tunnelType == aurora::gfx::InvalidDrawType) {
            s_tunnelType = aurora::gfx::register_draw_type({.label = "hyperspace tunnel", .draw = tunnelDraw});
            logf("hyperspace", "tunnel first drawn");
        }
        // the quad's depth: the depth buffer's own value at `keep` (the draw sets a 0..1 depth range)
        TunnelPayload p{};
        p.u.a[3] = keepBuf;
        p.u.b[0] = l.tunnelSecs, p.u.b[1] = l.tunnelTurn, p.u.b[2] = float(std::clamp(l.e.tunnelSpeed, 0.0, 10.0));
        p.u.b[3] = l.tunnelWhite;
        for (int i = 0; i < 3; i++) p.u.col[i] = l.e.tunnelColour[i];
        p.u.col[3] = l.tunnelAlpha;
        p.u.c[0] = 1.0f, p.u.c[1] = s_seed;  // (the beams brighten through the tunnel in the shader; not tied to the streaks' brightness)
        p.u.c[2] = l.tunnelFrac, p.u.c[3] = float(std::clamp(l.e.tunnelCurl, -0.5, 0.5));
        p.centre[0] = l.e.centre[0], p.centre[1] = l.e.centre[1];
        aurora::gfx::push_custom_draw(s_tunnelType, &p, sizeof p);
    }
    // 1) the streaks, behind every model (as stars_draw.cpp: just in front of the cleared depth)
    if (l.streakAlpha > 0.002f && l.viewOk) {
        if (s_streakType == aurora::gfx::InvalidDrawType) {
            s_streakType = aurora::gfx::register_draw_type({.label = "hyperspace streaks", .draw = streakDraw});
            logf("hyperspace", "streaks first drawn");
        }
        StreakPayload p{};
        p.slot = s_streakNext++ & 7;
        StreakU& u = s_streakSlots[p.slot];
        u = StreakU{};
        auto proj = gx.proj;
        if constexpr (aurora::gx::UseReversedZ) proj.m2 = proj.m2 * aurora::Vec4<float>{-1.f, -1.f, -1.f, -1.f};
        else proj.m2 = proj.m2 + proj.m3;
        aurora::gx::apply_widescreen_scale(proj);
        for (int r = 0; r < 4; r++)
            for (int c = 0; c < 4; c++) u.proj[r * 4 + c] = proj[r][c];
        for (int r = 0; r < 3; r++)
            for (int c = 0; c < 3; c++) u.rot[r * 4 + c] = l.rot[r * 3 + c];
        for (int i = 0; i < 3; i++) u.fwd[i] = l.fwd[i];
        u.fwd[3] = 1.4f;  // (80 degrees round the travel direction: past the screen's corners at the widest FOV)
        u.a[0] = l.streak, u.a[1] = l.streakAlpha;
        u.a[2] = float(0.75 * std::clamp(l.e.width, 0.1, 6.0));  // (half width in pixels at 1080 lines)
        const float off = aurora::gx::UseReversedZ ? 1.f - vp.zfar : vp.znear, range = vp.zfar - vp.znear;
        const float target = aurora::gx::UseReversedZ ? 2e-6f : 1.f - 2e-6f;
        u.b[2] = std::abs(range) > 1e-6f ? (target - off) / range : target;
        u.b[3] = 1.f;
        u.c[2] = s_seed, u.c[3] = l.squeeze;
        for (int i = 0; i < 3; i++) u.col[i] = l.e.streakColour[i];
        p.count = u32(double(kStreaks) * std::clamp(l.e.count, 0.0, 3.0));
        if (p.count) aurora::gfx::push_custom_draw(s_streakType, &p, sizeof p);
    }
    // 2) the background FOV, the zoom blur and the flash over the picture so far
    const bool squeeze = l.squeeze > 1.0005f;
    if (l.blur > 0.002f || l.flash > 0.002f || squeeze) {
        if (s_blurType == aurora::gfx::InvalidDrawType) s_blurType = aurora::gfx::register_draw_type({.label = "hyperspace blur", .draw = blurDraw});
        aurora::gfx::ResolvedTargets out;
        if (!aurora::gfx::resolve_pass({.color = true, .depth = squeeze}, out) || !out.color) return;
        BlurPayload pl{};
        pl.snap = out.color.Get();
        // (no depth copy: no squeeze, or your craft would be squeezed too)
        const bool haveDepth = squeeze && out.depth;
        pl.depth = haveDepth ? out.depth.Get() : out.color.Get();
        pl.u[0] = l.e.centre[0], pl.u[1] = l.e.centre[1], pl.u[2] = l.blur, pl.u[3] = 0.25f;
        pl.u[4] = l.e.flashColour[0], pl.u[5] = l.e.flashColour[1], pl.u[6] = l.e.flashColour[2], pl.u[7] = l.flash;
        pl.u[8] = haveDepth ? l.squeeze : 1.f, pl.u[9] = keepBuf, pl.u[10] = aurora::gx::UseReversedZ ? 1.f : 0.f;
        wgpuTextureViewAddRef(pl.snap);
        wgpuTextureViewAddRef(pl.depth);
        if (!aurora::gfx::push_custom_draw(s_blurType, &pl, sizeof pl)) {
            wgpuTextureViewRelease(pl.snap);
            wgpuTextureViewRelease(pl.depth);
        }
    }
}

}  // namespace rt::gfx::hyper

// ---- Lua: fx.hyperspace_exit / hyperspace_stop / get_hyperspace_state ----------------------------------------
namespace rt::lua::hyper {
namespace hs = rt::gfx::hyper;
namespace {
double num(const sol::table& t, const char* key, double def, double lo, double hi) {
    const sol::optional<double> v = t[key];
    return v && std::isfinite(*v) ? std::clamp(*v, lo, hi) : def;
}
// "#rrggbb" or 0xRRGGBB -> 0..1 each; false: neither
bool colourOf(const sol::object& o, float out[3]) {
    int rgb = 0;
    if (o.is<double>()) {
        const double v = o.as<double>();
        if (!(v >= 0 && v <= 0xFFFFFF)) return false;
        rgb = int(v);
    } else if (o.is<std::string>()) {
        const std::string s = o.as<std::string>();
        if (s.size() != 7 || s[0] != '#' || s.find_first_not_of("0123456789abcdefABCDEF", 1) != std::string::npos) return false;
        rgb = int(std::stoul(s.substr(1), nullptr, 16));
    } else {
        return false;
    }
    out[0] = float((rgb >> 16) & 255) / 255.f, out[1] = float((rgb >> 8) & 255) / 255.f, out[2] = float(rgb & 255) / 255.f;
    return true;
}
}  // namespace

void reset() { hs::stop(); }

void bind(sol::state& lua) {
    sol::table fx = ::rt::lua::apiTable(lua.lua_state(), "fx");
    // fx.hyperspace_exit([opts]) -> true, or false and why (hyperspace.h Exit for what each does)
    fx["hyperspace_exit"] = [](sol::optional<sol::table> o) -> std::tuple<bool, std::string> {
        if (!rd32(gaddr::kPlayer)) return {false, "not in a mission"};
        hs::Exit e;
        if (o) {
            const sol::table& t = *o;
            e.secs = num(t, "time", e.secs, 0.2, 10.0);
            e.fov = num(t, "fov", e.fov, 0.0, 150.0);
            e.streaks = num(t, "streaks", e.streaks, 0.0, 3.0);
            e.count = num(t, "count", e.count, 0.0, 3.0);
            e.width = num(t, "width", e.width, 0.1, 6.0);
            e.brightness = num(t, "brightness", e.brightness, 0.0, 4.0);
            e.blur = num(t, "blur", e.blur, 0.0, 1.0);
            e.flash = num(t, "flash", e.flash, 0.0, 1.0);
            e.flashSecs = num(t, "flash_time", e.flashSecs, 0.0, 3.0);
            e.speed = num(t, "speed", e.speed, 0.0, 20000.0);
            e.distance = num(t, "distance", e.distance, 0.0, 100000.0);
            e.brake = num(t, "brake", e.brake, 0.05, 1.0);
            e.tunnel = num(t, "tunnel", e.tunnel, 0.0, 30.0);
            e.tunnelSpin = num(t, "tunnel_spin", e.tunnelSpin, -2.0, 2.0);
            e.tunnelCurl = num(t, "tunnel_curl", e.tunnelCurl, -0.5, 0.5);
            e.tunnelSpeed = num(t, "tunnel_speed", e.tunnelSpeed, 0.0, 10.0);
            e.keep = num(t, "keep", e.keep, 1.0, 100000.0);
            if (const sol::optional<bool> r = t["fov_real"]; r) e.fovReal = *r;
            if (const sol::object c = t["tunnel_colour"]; c.valid() && c != sol::lua_nil && !colourOf(c, e.tunnelColour))
                return {false, "tunnel_colour is \"#rrggbb\" or 0xRRGGBB"};
            if (const sol::object c = t["flash_colour"]; c.valid() && c != sol::lua_nil && !colourOf(c, e.flashColour))
                return {false, "flash_colour is \"#rrggbb\" or 0xRRGGBB"};
            if (const sol::object c = t["streak_colour"]; c.valid() && c != sol::lua_nil && !colourOf(c, e.streakColour))
                return {false, "streak_colour is \"#rrggbb\" or 0xRRGGBB"};
            if (const sol::optional<sol::table> c = t["centre"]; c) {
                e.centre[0] = float(std::clamp(c->get_or(1, 0.0), -1.0, 1.0));
                e.centre[1] = float(std::clamp(c->get_or(2, 0.0), -1.0, 1.0));
            }
        }
        hs::start(e);
        return {true, ""};
    };
    // fx.hyperspace_stop(): gone at once (the FOV goes straight back)
    fx["hyperspace_stop"] = [] { hs::stop(); };
    // fx.get_hyperspace_state() -> playing, progress (0..1 through the tunnel and the exit), in the tunnel
    fx["get_hyperspace_state"] = [] { return std::make_tuple(hs::playing(), hs::progress(), hs::inTunnel()); };
}

}  // namespace rt::lua::hyper
