// Real stars over the space zone (gx_bridge.h StarField): an Aurora custom draw where weather.cpp's space particles
// are drawn (the kParticleMagic marker, before the batch).
//
// No buffers: each star is made in the vertex shader from its number (a hash): a direction (an even spread over the
// sky plus a denser band across it), a brightness (few bright, many faint) and a colour (blue-white to orange). Each
// is a small quad round the star's point at infinity; the fragment shader measures its distance from the middle in
// real screen pixels (the quad's own derivatives), so a star is a sharp round dot of a set pixel size at any
// resolution: a core about 1 - 2.5 pixels across, a soft glow round the bright ones, a slow twinkle. Along the band, faint
// soft blobs in its colour make the haze of a galaxy seen edge on (StarField galaxy / tilt / galaxyColour). Drawn just in
// front of the cleared depth (behind the ground, the planet and every model, in front of the skybox), depth tested,
// not written, added onto what is there.
#include "gx_bridge.h"

#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>

#include "../../../extern/aurora/lib/gx/gx.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace rt::gfx {
namespace {

constexpr u32 kStars = 7000;  // at count 1 (StarField::count: up to 4 times)
constexpr u32 kHaze = 900;  // the band's haze blobs (after the stars)
constexpr float kQuadPixels = 14.f;  // the quad's half size in pixels at 480 lines (the glow fits inside it)

struct Uniforms {
    float proj[16];
    float rot[12];      // world -> view, 3 rows (w unused)
    float params[4];    // x amount (0..1, fade), y size, z brightness, w time (seconds)
    float depth[4];     // x the clip z / w that lands just in front of the cleared depth, y the quad's half size (NDC)
    float band[4];      // the band's normal (world), w its strength (StarField::galaxy)
    float bandColour[4];
    u32 counts[4];      // x the stars, y the haze blobs
};
static_assert(sizeof(Uniforms) == 192);

struct Payload {
    aurora::gfx::Range uniforms;
    u32 quads;  // the stars then the haze blobs
};

const char* const kShader = R"(
struct U {
    proj: mat4x4f,
    rot0: vec4f, rot1: vec4f, rot2: vec4f,
    params: vec4f,
    depth: vec4f,
    band: vec4f,
    band_colour: vec4f,
    counts: vec4u,
};
@group(0) @binding(0) var<uniform> u: U;

struct VOut {
    @builtin(position) pos: vec4f,
    @location(0) q: vec2f,       // -1..1 across the quad
    @location(1) col: vec4f,     // rgb, a: brightness 0..1
    @location(2) @interpolate(flat) haze: u32,  // 1: a haze blob
};

fn hash(x: u32) -> u32 {
    var h = x * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (h >> 22u) ^ h;
}
fn rnd(i: u32, k: u32) -> f32 {
    return f32(hash(i * 16u + k) & 0xFFFFFFu) / 16777216.0;
}

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VOut {
    let i = vi / 6u;
    let k = vi % 6u;
    var out: VOut;
    let ox = select(-1.0, 1.0, k == 1u || k == 2u || k == 4u);
    let oy = select(-1.0, 1.0, k == 2u || k == 4u || k == 5u);
    out.q = vec2f(ox, oy);
    out.haze = 0u;
    let n = u.band.xyz;
    // the band's own axes: two lines across its normal
    var e1 = normalize(cross(n, vec3f(0.0, 0.0, 1.0)));
    if (abs(n.z) > 0.95) { e1 = normalize(cross(n, vec3f(1.0, 0.0, 0.0))); }
    let e2 = cross(n, e1);
    if (i >= u.counts.x) {
        // a haze blob: round the band, brightest toward its core, a soft patch a few degrees wide (perspective)
        let h = i - u.counts.x + 100000u;
        let ph = rnd(h, 0u) * 6.2831853;
        let off = (rnd(h, 1u) + rnd(h, 2u) + rnd(h, 3u) - 1.5) * 0.12;
        let d = normalize(e1 * cos(ph) + e2 * sin(ph) + n * off);
        let core = 0.35 + 0.65 * exp(-pow(ph - 3.14159, 2.0) / 1.2);
        let v = vec3f(dot(u.rot0.xyz, d), dot(u.rot1.xyz, d), dot(u.rot2.xyz, d));
        out.col = vec4f(u.band_colour.rgb, core * (0.5 + 0.5 * rnd(h, 4u)));
        out.haze = 1u;
        if (v.z >= -0.05 || u.band.w <= 0.0) {
            out.pos = vec4f(0.0, 0.0, 0.0, 1.0);
            return out;
        }
        let rad = 1000.0 * (0.05 + 0.09 * rnd(h, 5u));
        var p = vec4f(v * 1000.0 + vec3f(ox * rad, oy * rad, 0.0), 1.0) * u.proj;
        p = p / p.w;
        out.pos = vec4f(p.xy, u.depth.x, 1.0);
        return out;
    }
    // a star's direction: a share of them crowd round the band (a galaxy seen edge on), the rest even
    let z = rnd(i, 0u) * 2.0 - 1.0;
    let ph = rnd(i, 1u) * 6.2831853;
    var d = vec3f(sqrt(max(0.0, 1.0 - z * z)) * cos(ph), z, sqrt(max(0.0, 1.0 - z * z)) * sin(ph));
    if (rnd(i, 2u) < clamp(0.33 * u.band.w, 0.0, 0.6)) {
        let spread = (rnd(i, 3u) + rnd(i, 4u) - 1.0) * 0.22;
        d = normalize(d - n * dot(d, n) * (1.0 - spread));
    }
    let v = vec3f(dot(u.rot0.xyz, d), dot(u.rot1.xyz, d), dot(u.rot2.xyz, d));
    // brightness: many faint, a few bright
    let b = pow(rnd(i, 5u), 6.0);
    // colour: blue-white, white, yellow-white, orange
    let t = rnd(i, 6u);
    var c = vec3f(1.0, 0.97, 0.93);
    if (t < 0.18) { c = vec3f(0.72, 0.82, 1.0); }
    else if (t < 0.32) { c = vec3f(0.86, 0.91, 1.0); }
    else if (t > 0.9) { c = vec3f(1.0, 0.78, 0.55); }
    else if (t > 0.75) { c = vec3f(1.0, 0.92, 0.75); }
    let tw = 0.8 + 0.2 * sin(u.params.w * (1.3 + 3.0 * rnd(i, 7u)) + rnd(i, 8u) * 6.2831853);
    out.col = vec4f(c, clamp((0.18 + 0.82 * b) * tw, 0.0, 1.0));
    var p = vec4f(v * 1000.0, 1.0) * u.proj;
    if (v.z >= 0.0 || p.w <= 0.0) {
        out.pos = vec4f(0.0, 0.0, 0.0, 1.0);  // (behind the eye: nothing drawn)
        return out;
    }
    p = p / p.w;
    out.pos = vec4f(p.xy + out.q * u.depth.y, u.depth.x, 1.0);
    return out;
}

@fragment
fn fs_main(in: VOut) -> @location(0) vec4f {
    // the quad's size in pixels (its derivatives, before any branch), so a star is measured in real pixels
    let fw = vec2f(fwidth(in.q.x), fwidth(in.q.y));
    if (in.haze == 1u) {
        let a = exp(-3.0 * dot(in.q, in.q)) * in.col.a * 0.035 * u.band.w * u.params.x;
        if (a <= 0.0005) { discard; }
        return vec4f(in.col.rgb * a, 1.0);
    }
    let px = in.q / max(fw, vec2f(1e-6));
    let r = length(px);
    let lines = 2.0 / max(fw.y * u.depth.y, 1e-6);          // the target's height in pixels
    let scale = u.params.y * sqrt(max(1.0, lines / 1080.0));  // (a bit bigger on big screens, never blurred)
    let b = in.col.a;
    let core = (0.55 + 0.75 * b) * scale;                    // radius in pixels
    let disc = clamp(core + 0.5 - r, 0.0, 1.0);              // one pixel of anti-aliasing at the edge
    let glowR = (1.5 + 6.0 * b) * scale;
    let glow = b * b * exp(-r * r / (glowR * glowR)) * 0.6;
    let a = (disc * (0.35 + 0.65 * b) + glow) * u.params.x * u.params.z;
    if (a <= 0.002) { discard; }
    return vec4f(in.col.rgb * a, 1.0);
}
)";

aurora::gfx::DrawTypeId s_type = aurora::gfx::InvalidDrawType;

struct Pipe {
    wgpu::RenderPipeline pipeline;
    wgpu::BindGroupLayout bgl;
};

void draw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
          void*) {
    if (size != sizeof(Payload)) return;
    Payload p;
    memcpy(&p, payload, sizeof p);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount) return;
    static std::unordered_map<u64, Pipe> pipes;
    Pipe& pp = pipes[layout.key];
    if (!pp.pipeline) {
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "stars"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        const wgpu::BindGroupLayoutEntry entry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
            .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(Uniforms)}};
        const wgpu::BindGroupLayoutDescriptor bd{.label = "stars", .entryCount = 1, .entries = &entry};
        pp.bgl = ctx.device.CreateBindGroupLayout(&bd);
        const wgpu::PipelineLayoutDescriptor pld{.label = "stars", .bindGroupLayoutCount = 1, .bindGroupLayouts = &pp.bgl};
        const wgpu::PipelineLayout pl = ctx.device.CreatePipelineLayout(&pld);
        // added onto the scene (the colour is already times its strength)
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
            .label = "stars",
            .layout = pl,
            .vertex = {.module = module, .entryPoint = "vs_main"},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList, .cullMode = wgpu::CullMode::None},
            .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
            .multisample = {.count = layout.sampleCount},
            .fragment = &fs,
        };
        pp.pipeline = ctx.device.CreateRenderPipeline(&rd);
    }
    const wgpu::BindGroupEntry bge{.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(Uniforms)};
    const wgpu::BindGroupDescriptor bgd{.label = "stars", .layout = pp.bgl, .entryCount = 1, .entries = &bge};
    const wgpu::BindGroup bg = ctx.device.CreateBindGroup(&bgd);
    pass.SetPipeline(pp.pipeline);
    pass.SetBindGroup(0, bg);
    pass.Draw(p.quads * 6);
}


// ---- the sky nebula (Ison remake 2026-12-09): the goal is Ison Corridor's skybox nebula (green-white wisps curling
// round a dark eye, the ison_1 / ison_2 skies) for any space level. A 32 x 32 grid of quads round the nebula's
// middle direction (to its edge, at most 74 degrees across each way), each corner a world direction projected like the
// stars (clipped by the GPU, so quads behind the eye are fine). The fragment shader makes the cloud from the direction:
// polar coordinates round the middle, the angle curled toward the middle (swirl), domain-warped 3D value-noise fbm for
// the wisps plus ridged noise for the bright filaments, a soft round fall-off to the edge and a dark eye in the middle.
// Added onto the scene like the stars, just in front of the cleared depth (behind everything else).
constexpr u32 kNebulaGrid = 16;  // per cube face (the whole sky: 6 faces)

struct NebulaUniforms {
    float proj[16];
    float rot[12];
    float centre[4];   // xyz the middle (world), w the size (radians)
    float e1[4];       // the middle's own axes; w the grid's half extent (radians)
    float e2[4];       // w the clip depth
    float colA[4];     // the wisps, w the strength (x the fade)
    float colB[4];     // the cores, w the dark eye
    float misc[4];     // x swirl, y seed, z time x motion
};
static_assert(sizeof(NebulaUniforms) == 208);

const char* const kNebulaShader = R"(
struct U {
    proj: mat4x4f,
    rot0: vec4f, rot1: vec4f, rot2: vec4f,
    centre: vec4f,
    e1: vec4f,
    e2: vec4f,
    col_a: vec4f,
    col_b: vec4f,
    misc: vec4f,
};
@group(0) @binding(0) var<uniform> u: U;

struct VOut {
    @builtin(position) pos: vec4f,
    @location(0) dir: vec3f,
};

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VOut {
    // a cube round the eye, 6 faces of g x g quads, so the nebula can reach any part of the sky
    let g = 16u;
    let face = vi / (g * g * 6u);
    let i = (vi / 6u) % (g * g);
    let k = vi % 6u;
    let gx = f32(i % g) + select(0.0, 1.0, k == 1u || k == 2u || k == 4u);
    let gy = f32(i / g) + select(0.0, 1.0, k == 2u || k == 4u || k == 5u);
    let a = gx / f32(g) * 2.0 - 1.0;
    let b = gy / f32(g) * 2.0 - 1.0;
    let ax = face / 2u;
    let sg = select(-1.0, 1.0, face % 2u == 0u);
    var n = vec3f(0.0); var t1 = vec3f(0.0); var t2 = vec3f(0.0);
    if (ax == 0u) { n = vec3f(sg, 0.0, 0.0); t1 = vec3f(0.0, 1.0, 0.0); t2 = vec3f(0.0, 0.0, 1.0); }
    else if (ax == 1u) { n = vec3f(0.0, sg, 0.0); t1 = vec3f(0.0, 0.0, 1.0); t2 = vec3f(1.0, 0.0, 0.0); }
    else { n = vec3f(0.0, 0.0, sg); t1 = vec3f(1.0, 0.0, 0.0); t2 = vec3f(0.0, 1.0, 0.0); }
    let d = normalize(n + t1 * a + t2 * b);
    let v = vec3f(dot(u.rot0.xyz, d), dot(u.rot1.xyz, d), dot(u.rot2.xyz, d));
    let p = vec4f(v * 1000.0, 1.0) * u.proj;
    var out: VOut;
    out.pos = vec4f(p.xy, u.e2.w * p.w, p.w);
    out.dir = d;
    return out;
}

fn hash3(p: vec3f) -> f32 {
    var q = fract(p * 0.1031);
    q = q + dot(q, q.zyx + 31.32);
    return fract((q.x + q.y) * q.z);
}
fn vnoise(p: vec3f) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let w = f * f * (3.0 - 2.0 * f);
    let n000 = hash3(i);
    let n100 = hash3(i + vec3f(1.0, 0.0, 0.0));
    let n010 = hash3(i + vec3f(0.0, 1.0, 0.0));
    let n110 = hash3(i + vec3f(1.0, 1.0, 0.0));
    let n001 = hash3(i + vec3f(0.0, 0.0, 1.0));
    let n101 = hash3(i + vec3f(1.0, 0.0, 1.0));
    let n011 = hash3(i + vec3f(0.0, 1.0, 1.0));
    let n111 = hash3(i + vec3f(1.0, 1.0, 1.0));
    return mix(mix(mix(n000, n100, w.x), mix(n010, n110, w.x), w.y), mix(mix(n001, n101, w.x), mix(n011, n111, w.x), w.y), w.z);
}
fn fbm(p0: vec3f) -> f32 {
    var p = p0;
    var s = 0.0;
    var a = 0.5;
    for (var o = 0; o < 6; o++) {
        s += a * vnoise(p);
        p = p * 2.03 + vec3f(1.7, 9.2, 3.1);
        a *= 0.5;
    }
    return s;
}

@fragment
fn fs_main(in: VOut) -> @location(0) vec4f {
    let d = normalize(in.dir);
    let c = u.centre.xyz;
    let r = acos(clamp(dot(d, c), -1.0, 1.0)) / max(u.centre.w, 0.01);  // 0 in the middle, 1 at the soft edge
    let lobe = exp(-pow((r - 0.42) / 0.5, 2.0) * 1.6);  // a ring round the eye, gone by about 1.4 x the size
    if (lobe < 0.003) { discard; }
    // polar coordinates round the middle, the angle curled toward it
    // (MOTION: the wisps turn slowly round the eye, faster near it, and slowly change shape)
    let th = atan2(dot(d, u.e2.xyz), dot(d, u.e1.xyz)) + u.misc.x * 1.6 * exp(-r * 1.3) + u.misc.z * 0.012 * (0.4 + exp(-r * 1.5));
    let seed = vec3f(u.misc.y * 17.13, u.misc.y * 5.71, u.misc.y * 11.37);
    let p = vec3f(cos(th) * r * 2.6, sin(th) * r * 2.6, u.misc.z * 0.015) + seed;
    let warp = vec3f(fbm(p * 1.3), fbm(p * 1.3 + vec3f(5.2, 1.3, 2.8)), fbm(p * 1.3 + vec3f(9.1, 4.7, 7.3)));
    let n = fbm(p * 1.4 + warp * 1.1);
    let ridge = 1.0 - abs(2.0 * fbm(p * 2.6 + warp * 1.4) - 1.0);
    var dens = smoothstep(0.36, 0.72, n) * lobe * 1.3;
    dens += pow(ridge, 6.0) * lobe * 0.8 * smoothstep(0.3, 0.55, n);
    // the dark eye
    dens *= 1.0 - u.col_b.w * (1.0 - smoothstep(0.16, 0.4, r));
    if (dens <= 0.003) { discard; }
    let core = smoothstep(0.5, 1.15, dens);
    let col = mix(u.col_a.rgb, u.col_b.rgb, core) * dens * u.col_a.w;
    return vec4f(col, 1.0);
}
)";

aurora::gfx::DrawTypeId s_nebulaType = aurora::gfx::InvalidDrawType;

void nebulaDrawCb(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
                  void*) {
    if (size != sizeof(aurora::gfx::Range)) return;
    aurora::gfx::Range r;
    memcpy(&r, payload, sizeof r);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount) return;
    static std::unordered_map<u64, Pipe> pipes;
    Pipe& pp = pipes[layout.key];
    if (!pp.pipeline) {
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kNebulaShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "nebula"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        const wgpu::BindGroupLayoutEntry entry{
            .binding = 0,
            .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
            .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(NebulaUniforms)}};
        const wgpu::BindGroupLayoutDescriptor bd{.label = "nebula", .entryCount = 1, .entries = &entry};
        pp.bgl = ctx.device.CreateBindGroupLayout(&bd);
        const wgpu::PipelineLayoutDescriptor pld{.label = "nebula", .bindGroupLayoutCount = 1, .bindGroupLayouts = &pp.bgl};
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
            .label = "nebula",
            .layout = pl,
            .vertex = {.module = module, .entryPoint = "vs_main"},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList, .cullMode = wgpu::CullMode::None},
            .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
            .multisample = {.count = layout.sampleCount},
            .fragment = &fs,
        };
        pp.pipeline = ctx.device.CreateRenderPipeline(&rd);
    }
    const wgpu::BindGroupEntry bge{.binding = 0, .buffer = ctx.uniformBuffer, .offset = r.offset, .size = sizeof(NebulaUniforms)};
    const wgpu::BindGroupDescriptor bgd{.label = "nebula", .layout = pp.bgl, .entryCount = 1, .entries = &bge};
    const wgpu::BindGroup bg = ctx.device.CreateBindGroup(&bgd);
    pass.SetPipeline(pp.pipeline);
    pass.SetBindGroup(0, bg);
    pass.Draw(kNebulaGrid * kNebulaGrid * 6 * 6);
}

// (from starsDraw, with its projection and depth)
void nebulaDraw(const StarField& s, const float proj[16], float depth) {
    if (s.nebula <= 0.f || s.amount <= 0.f) return;
    if (s_nebulaType == aurora::gfx::InvalidDrawType) s_nebulaType = aurora::gfx::register_draw_type({.label = "nebula", .draw = nebulaDrawCb});
    NebulaUniforms u{};
    memcpy(u.proj, proj, sizeof u.proj);
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) u.rot[r * 4 + c] = s.rot[r * 3 + c];
    float c[3] = {s.nebulaDir[0], s.nebulaDir[1], s.nebulaDir[2]};
    const float cl = std::sqrt(c[0] * c[0] + c[1] * c[1] + c[2] * c[2]);
    if (cl < 1e-4f) return;
    for (float& x : c) x /= cl;
    // its own axes: e1 level (across world up), e2 the rest
    float e1[3] = {c[2], 0.f, -c[0]};
    float l1 = std::sqrt(e1[0] * e1[0] + e1[2] * e1[2]);
    if (l1 < 1e-3f) e1[0] = 1.f, e1[2] = 0.f, l1 = 1.f;
    for (float& x : e1) x /= l1;
    const float e2[3] = {c[1] * e1[2] - c[2] * e1[1], c[2] * e1[0] - c[0] * e1[2], c[0] * e1[1] - c[1] * e1[0]};
    const float size = std::clamp(s.nebulaSize, 0.05f, 3.f);
    for (int i = 0; i < 3; i++) u.centre[i] = c[i], u.e1[i] = e1[i], u.e2[i] = e2[i];
    u.centre[3] = size;
    u.e2[3] = depth;
    for (int i = 0; i < 3; i++) u.colA[i] = s.nebulaColour[i], u.colB[i] = s.nebulaColour2[i];
    u.colA[3] = std::clamp(s.nebula, 0.f, 4.f) * s.amount * 0.9f;
    u.colB[3] = std::clamp(s.nebulaHole, 0.f, 1.f);
    u.misc[0] = std::clamp(s.nebulaSwirl, 0.f, 4.f), u.misc[1] = s.nebulaSeed;
    u.misc[2] = std::fmod(s.time, 100000.f) * std::clamp(s.nebulaMotion, 0.f, 4.f);
    const aurora::gfx::Range r = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&u), sizeof u);
    if (!r.size) return;
    aurora::gfx::push_custom_draw(s_nebulaType, &r, sizeof r);
}

}  // namespace

void starsDraw(const StarField& s) {
    if (!s.on || s.amount <= 0.f || (aurora::gfx::is_offscreen() && !secondView())) return;
    const bool starsOn = s.brightness > 0.f && s.size > 0.f && s.count > 0.f;  // (the nebula draws without them)
    const auto& gx = aurora::gx::g_gxState;
    if (gx.projType != GX_PERSPECTIVE) return;
    if (s_type == aurora::gfx::InvalidDrawType) s_type = aurora::gfx::register_draw_type({.label = "stars", .draw = draw});
    Uniforms u{};
    // the projection as Aurora's own vertex shaders get it (as terrain_draw.cpp)
    auto proj = gx.proj;
    if constexpr (aurora::gx::UseReversedZ) proj.m2 = proj.m2 * aurora::Vec4<float>{-1.f, -1.f, -1.f, -1.f};
    else proj.m2 = proj.m2 + proj.m3;
    aurora::gx::apply_widescreen_scale(proj);
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) u.proj[r * 4 + c] = proj[r][c];
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) u.rot[r * 4 + c] = s.rot[r * 3 + c];
    u.params[0] = s.amount, u.params[1] = s.size, u.params[2] = s.brightness, u.params[3] = s.time;
    // the depth just in front of the cleared depth: past the ground's farthest (1e-5, terrain_draw.cpp), in front of
    // the skybox (gx_bridge.cpp skyCube, about 6e-8); the viewport's depth range undone
    const auto& vp = gx.logicalViewport;
    const float off = aurora::gx::UseReversedZ ? 1.f - vp.zfar : vp.znear, range = vp.zfar - vp.znear;
    const float target = aurora::gx::UseReversedZ ? 2e-6f : 1.f - 2e-6f;
    u.depth[0] = std::abs(range) > 1e-6f ? (target - off) / range : target;
    u.depth[1] = kQuadPixels * std::max(1.f, s.size) * 2.f / 480.f;
    nebulaDraw(s, u.proj, u.depth[0]);  // (behind the stars: drawn first, both added on)
    if (!starsOn) return;
    // the band: its normal tilted from straight up by tilt, toward a fixed side
    const float ts = std::sin(s.tilt), tc = std::cos(s.tilt);
    u.band[0] = ts * 0.6f, u.band[1] = tc, u.band[2] = ts * 0.8f, u.band[3] = std::clamp(s.galaxy, 0.f, 4.f);
    for (int i = 0; i < 3; i++) u.bandColour[i] = s.galaxyColour[i];
    u.counts[0] = u32(float(kStars) * std::clamp(s.count, 0.f, 4.f));
    u.counts[1] = s.galaxy > 0.f ? kHaze : 0;
    const aurora::gfx::Range r = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&u), sizeof u);
    if (!r.size) return;
    const Payload p{r, u.counts[0] + u.counts[1]};
    if (!p.quads) return;
    aurora::gfx::push_custom_draw(s_type, &p, sizeof p);
}

}  // namespace rt::gfx
