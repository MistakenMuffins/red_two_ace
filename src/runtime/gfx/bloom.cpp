// Bloom from the glow target (bloom.h). Game thread: mark / run (push the work); render worker
// thread: the encoder task (blur) and the custom draw (add onto the picture).
#include "bloom.h"

#include "glow.h"
#include "../gfx_settings.h"
#include "../runtime.h"
#include "../tunables.h"

#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace rt::gfx::bloom {
namespace {

std::atomic<float> s_luaStrength{-1.f};  // glow.bloom (-1: graphics.json's)

constexpr int kMaxLevels = 6;  // 1/2 .. 1/64 of the picture
// how many of them the halo uses: fewer = a smaller halo (engine_scripts\bloom.json, live). 2026-12-05
// (HugeBloom.png): the Falcon's engines made a halo half the screen wide with all 6
RT_TUNE(kBloomLevels, "bloom", "levels", 4.f, 1.f, 6.f, 1.f,
        "how far the glow halo spreads: 1 = tight (1/2 of the picture's size per step) .. 6 = huge (was 6)");

// --- render worker thread --------------------------------------------------------------------

const char* kBlurShader = R"(
@group(0) @binding(0) var src: texture_2d<f32>;
@group(0) @binding(1) var samp: sampler;
@group(0) @binding(2) var dst: texture_storage_2d<rgba16float, write>;
@group(0) @binding(3) var same: texture_2d<f32>;

fn tap(uv: vec2f, o: vec2f, t: vec2f) -> vec3f {
    return min(textureSampleLevel(src, samp, uv + o * t, 0.0).rgb, vec3f(64.0));
}

// 13-tap downsample (as in Jimenez, "Next generation post processing in Call of Duty")
@compute @workgroup_size(8, 8)
fn down(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(dst);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size);
    let t = 1.0 / vec2f(textureDimensions(src));
    let a = tap(uv, vec2f(-2.0, -2.0), t);
    let b = tap(uv, vec2f(0.0, -2.0), t);
    let c = tap(uv, vec2f(2.0, -2.0), t);
    let d = tap(uv, vec2f(-2.0, 0.0), t);
    let e = tap(uv, vec2f(0.0, 0.0), t);
    let f = tap(uv, vec2f(2.0, 0.0), t);
    let g = tap(uv, vec2f(-2.0, 2.0), t);
    let h = tap(uv, vec2f(0.0, 2.0), t);
    let i = tap(uv, vec2f(2.0, 2.0), t);
    let j = tap(uv, vec2f(-1.0, -1.0), t);
    let k = tap(uv, vec2f(1.0, -1.0), t);
    let l = tap(uv, vec2f(-1.0, 1.0), t);
    let m = tap(uv, vec2f(1.0, 1.0), t);
    let o = e * 0.125 + (a + c + g + i) * 0.03125 + (b + d + f + h) * 0.0625 + (j + k + l + m) * 0.125;
    textureStore(dst, vec2i(id.xy), vec4f(o, 1.0));
}

// 3x3 tent upsample of the smaller level, added to this level's downsample
@compute @workgroup_size(8, 8)
fn up(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(dst);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size);
    let t = 1.0 / vec2f(textureDimensions(src));
    var o = tap(uv, vec2f(0.0, 0.0), t) * 4.0;
    o += (tap(uv, vec2f(-1.0, 0.0), t) + tap(uv, vec2f(1.0, 0.0), t) + tap(uv, vec2f(0.0, -1.0), t) +
          tap(uv, vec2f(0.0, 1.0), t)) * 2.0;
    o += tap(uv, vec2f(-1.0, -1.0), t) + tap(uv, vec2f(1.0, -1.0), t) + tap(uv, vec2f(-1.0, 1.0), t) +
         tap(uv, vec2f(1.0, 1.0), t);
    let s = textureLoad(same, vec2i(id.xy), 0).rgb;
    textureStore(dst, vec2i(id.xy), vec4f(s + o / 16.0, 1.0));
}
)";

const char* kCompositeShader = R"(
@group(0) @binding(0) var bloom: texture_2d<f32>;
@group(0) @binding(1) var samp: sampler;
@group(0) @binding(2) var<uniform> u: vec4f;  // x strength, yz the target's size

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], 0.0, 1.0);
}

@fragment
fn fs_main(@builtin(position) p: vec4f) -> @location(0) vec4f {
    let c = textureSampleLevel(bloom, samp, p.xy / u.yz, 0.0).rgb * u.x;
    return vec4f(c, 0.0);
}
)";

struct Chain {
    u32 w = 0, h = 0;  // the glow target's size
    int levels = 0;
    std::array<wgpu::Texture, kMaxLevels> down, up;
    std::array<wgpu::TextureView, kMaxLevels> downV, upV;
};

struct Worker {
    bool init = false;
    wgpu::ComputePipeline down, up;
    wgpu::BindGroupLayout downBgl, upBgl;
    wgpu::Sampler samp;
    Chain chain;
    bool ready = false;  // the chain holds this pass's blur (the composite draws it)
    int used = 0;        // the levels that blur used (kBloomLevels, at most the chain's)
    wgpu::Buffer uniform;
};
Worker s_w;

void workerInit(const wgpu::Device& dev) {
    if (s_w.init) return;
    s_w.init = true;
    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = kBlurShader;
    const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "bloom blur"};
    const wgpu::ShaderModule module = dev.CreateShaderModule(&md);
    const auto layout = [&](bool withSame) {
        std::array<wgpu::BindGroupLayoutEntry, 4> e{};
        e[0] = {.binding = 0,
                .visibility = wgpu::ShaderStage::Compute,
                .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}};
        e[1] = {.binding = 1, .visibility = wgpu::ShaderStage::Compute, .sampler = {.type = wgpu::SamplerBindingType::Filtering}};
        e[2] = {.binding = 2,
                .visibility = wgpu::ShaderStage::Compute,
                .storageTexture = {.access = wgpu::StorageTextureAccess::WriteOnly,
                                   .format = wgpu::TextureFormat::RGBA16Float,
                                   .viewDimension = wgpu::TextureViewDimension::e2D}};
        e[3] = {.binding = 3,
                .visibility = wgpu::ShaderStage::Compute,
                .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}};
        const wgpu::BindGroupLayoutDescriptor d{.label = "bloom", .entryCount = withSame ? 4u : 3u, .entries = e.data()};
        return dev.CreateBindGroupLayout(&d);
    };
    s_w.downBgl = layout(false);
    s_w.upBgl = layout(true);
    const auto pipe = [&](const wgpu::BindGroupLayout& bgl, const char* entry) {
        const wgpu::PipelineLayoutDescriptor pld{.label = "bloom", .bindGroupLayoutCount = 1, .bindGroupLayouts = &bgl};
        const wgpu::ComputePipelineDescriptor cd{
            .label = entry, .layout = dev.CreatePipelineLayout(&pld), .compute = {.module = module, .entryPoint = entry}};
        return dev.CreateComputePipeline(&cd);
    };
    s_w.down = pipe(s_w.downBgl, "down");
    s_w.up = pipe(s_w.upBgl, "up");
    const wgpu::SamplerDescriptor sd{.label = "bloom",
                                     .addressModeU = wgpu::AddressMode::ClampToEdge,
                                     .addressModeV = wgpu::AddressMode::ClampToEdge,
                                     .magFilter = wgpu::FilterMode::Linear,
                                     .minFilter = wgpu::FilterMode::Linear};
    s_w.samp = dev.CreateSampler(&sd);
    const wgpu::BufferDescriptor ubd{
        .label = "bloom", .usage = wgpu::BufferUsage::Uniform | wgpu::BufferUsage::CopyDst, .size = 16};
    s_w.uniform = dev.CreateBuffer(&ubd);
}

void chainFor(const wgpu::Device& dev, u32 w, u32 h) {
    Chain& c = s_w.chain;
    if (c.w == w && c.h == h && c.levels) return;
    c = {};
    c.w = w, c.h = h;
    u32 lw = w, lh = h;
    for (int i = 0; i < kMaxLevels; i++) {
        lw = std::max(1u, lw / 2), lh = std::max(1u, lh / 2);
        if (i > 0 && (lw < 4 || lh < 4)) break;
        const auto make = [&](const char* label) {
            const wgpu::TextureDescriptor d{
                .label = label,
                .usage = wgpu::TextureUsage::StorageBinding | wgpu::TextureUsage::TextureBinding,
                .size = {lw, lh, 1},
                .format = wgpu::TextureFormat::RGBA16Float,
            };
            return dev.CreateTexture(&d);
        };
        c.down[i] = make("bloom down");
        c.downV[i] = c.down[i].CreateView();
        c.up[i] = make("bloom up");
        c.upV[i] = c.up[i].CreateView();
        c.levels = i + 1;
    }
}

void dispatch(wgpu::ComputePassEncoder& pass, const wgpu::Device& dev, bool upPass, const wgpu::TextureView& src,
              const wgpu::TextureView& dst, const wgpu::TextureView& same, const wgpu::Texture& dstTex) {
    std::array<wgpu::BindGroupEntry, 4> e{};
    e[0] = {.binding = 0, .textureView = src};
    e[1] = {.binding = 1, .sampler = s_w.samp};
    e[2] = {.binding = 2, .textureView = dst};
    e[3] = {.binding = 3, .textureView = same};
    const wgpu::BindGroupDescriptor d{
        .label = "bloom", .layout = upPass ? s_w.upBgl : s_w.downBgl, .entryCount = upPass ? 4u : 3u, .entries = e.data()};
    pass.SetPipeline(upPass ? s_w.up : s_w.down);
    pass.SetBindGroup(0, dev.CreateBindGroup(&d));
    pass.DispatchWorkgroups((dstTex.GetWidth() + 7) / 8, (dstTex.GetHeight() + 7) / 8, 1);
}

struct BlurPayload {
    WGPUTextureView glow;  // the glow target's copy (a reference held for the task)
    WGPUTexture glowTex;
};

void blurTask(const aurora::gfx::EncoderTaskContext& ctx, const wgpu::CommandEncoder& cmd, const void* payload,
              size_t size, void*) {
    s_w.ready = false;
    if (size != sizeof(BlurPayload)) return;
    BlurPayload p;
    memcpy(&p, payload, sizeof p);
    const wgpu::TextureView glow = wgpu::TextureView::Acquire(p.glow);
    const wgpu::Texture glowTex = wgpu::Texture::Acquire(p.glowTex);
    if (!glow || !glowTex) return;
    workerInit(ctx.device);
    chainFor(ctx.device, glowTex.GetWidth(), glowTex.GetHeight());
    Chain& c = s_w.chain;
    if (!c.levels) return;
    const int n = std::clamp(int(std::lround(kBloomLevels)), 1, c.levels);
    s_w.used = n;
    const wgpu::ComputePassDescriptor cpd{.label = "bloom"};
    wgpu::ComputePassEncoder pass = cmd.BeginComputePass(&cpd);
    for (int i = 0; i < n; i++) dispatch(pass, ctx.device, false, i ? c.downV[i - 1] : glow, c.downV[i], {}, c.down[i]);
    // up[last] is down[last]; up[i] = down[i] + tent(up[i + 1])
    for (int i = n - 2; i >= 0; i--) {
        const wgpu::TextureView& low = i == n - 2 ? c.downV[i + 1] : c.upV[i + 1];
        dispatch(pass, ctx.device, true, low, c.upV[i], c.downV[i], c.up[i]);
    }
    pass.End();
    s_w.ready = true;
}

struct CompositePayload {
    float strength;
};

void compositeDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload,
                   size_t size, void*) {
    if (size != sizeof(CompositePayload) || !s_w.ready) return;
    s_w.ready = false;
    CompositePayload cp;
    memcpy(&cp, payload, sizeof cp);
    const auto& layout = ctx.layout;
    const Chain& c = s_w.chain;
    if (!layout.colorAttachmentCount || !c.levels) return;
    // one pipeline per render target layout
    static std::unordered_map<u64, wgpu::RenderPipeline> pipes;
    static wgpu::BindGroupLayout bgl;
    wgpu::RenderPipeline& pipe = pipes[layout.key];
    if (!pipe) {
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kCompositeShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "bloom composite"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        if (!bgl) {
            const wgpu::BindGroupLayoutEntry e[3] = {
                {.binding = 0,
                 .visibility = wgpu::ShaderStage::Fragment,
                 .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
                {.binding = 1, .visibility = wgpu::ShaderStage::Fragment, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
                {.binding = 2,
                 .visibility = wgpu::ShaderStage::Fragment,
                 .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = 16}},
            };
            const wgpu::BindGroupLayoutDescriptor bd{.label = "bloom composite", .entryCount = 3, .entries = e};
            bgl = ctx.device.CreateBindGroupLayout(&bd);
        }
        const wgpu::PipelineLayoutDescriptor pld{.label = "bloom composite", .bindGroupLayoutCount = 1, .bindGroupLayouts = &bgl};
        // added onto the colour; the alpha (the game's destination alpha) and the other targets untouched
        const wgpu::BlendState add{
            .color = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::One, .dstFactor = wgpu::BlendFactor::One},
            .alpha = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::Zero, .dstFactor = wgpu::BlendFactor::One},
        };
        std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
        for (u32 i = 0; i < layout.colorAttachmentCount; i++)
            targets[i] = {.format = layout.colorAttachments[i].format,
                          .writeMask = i == aurora::gfx::SceneColorAttachmentIndex ? wgpu::ColorWriteMask::All
                                                                                   : wgpu::ColorWriteMask::None};
        targets[aurora::gfx::SceneColorAttachmentIndex].blend = &add;
        const wgpu::FragmentState fs{
            .module = module, .entryPoint = "fs_main", .targetCount = layout.colorAttachmentCount, .targets = targets.data()};
        const wgpu::DepthStencilState ds{
            .format = layout.depthStencilFormat, .depthWriteEnabled = false, .depthCompare = wgpu::CompareFunction::Always};
        const wgpu::RenderPipelineDescriptor rd{
            .label = "bloom composite",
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
    const float u[4] = {cp.strength, float(w), float(h), 0.f};
    ctx.queue.WriteBuffer(s_w.uniform, 0, u, sizeof u);
    const wgpu::TextureView& result = (s_w.used ? s_w.used : c.levels) > 1 ? c.upV[0] : c.downV[0];
    const wgpu::BindGroupEntry e[3] = {{.binding = 0, .textureView = result},
                                       {.binding = 1, .sampler = s_w.samp},
                                       {.binding = 2, .buffer = s_w.uniform, .size = 16}};
    const wgpu::BindGroupDescriptor bgd{.label = "bloom composite", .layout = bgl, .entryCount = 3, .entries = e};
    pass.SetPipeline(pipe);
    pass.SetBindGroup(0, ctx.device.CreateBindGroup(&bgd));
    pass.SetViewport(0.f, 0.f, float(w), float(h), 0.f, 1.f);
    pass.SetScissorRect(0, 0, w, h);
    pass.Draw(3);
}

// --- game thread ------------------------------------------------------------------------------

aurora::gfx::EncoderTaskId s_blurType = aurora::gfx::InvalidEncoderTask;
aurora::gfx::DrawTypeId s_compositeType = aurora::gfx::InvalidDrawType;

bool wanted() { return gfxsettings::bloom() && strength() > 0.f && glow::any(); }

}  // namespace

float strength() {
    const float l = s_luaStrength.load(std::memory_order_relaxed);
    return l >= 0.f ? l : float(gfxsettings::bloomStrength());
}

void setStrength(double s) { s_luaStrength.store(s < 0 ? -1.f : std::min(float(s), 8.f), std::memory_order_relaxed); }

void mark() {
    if (!wanted()) return;
    wr8(0xCC008000, 0x61);  // in order with the game's own commands (as the weather's marker)
    wr32(0xCC008000, 0x7E000000u | kBloomMagic);
}

void run() {
    if (aurora::gfx::is_offscreen() || !wanted()) return;
    if (s_blurType == aurora::gfx::InvalidEncoderTask) {
        s_blurType = aurora::gfx::register_encoder_task_type({.label = "bloom blur", .callback = blurTask});
        s_compositeType = aurora::gfx::register_draw_type({.label = "bloom composite", .draw = compositeDraw});
        logf("glow", "bloom on (strength %.2f)", strength());
    }
    aurora::gfx::ResolvedTargets out;
    // (the first call turns Aurora's glow target on from the next frame; until then no glow comes back)
    if (!aurora::gfx::resolve_pass({.color = false, .glow = true}, out) || !out.glow) return;
    BlurPayload bp{out.glow.Get(), out.glowTexture.Get()};
    wgpuTextureViewAddRef(bp.glow);
    wgpuTextureAddRef(bp.glowTex);
    if (!aurora::gfx::push_encoder_task(s_blurType, &bp, sizeof bp)) {
        wgpuTextureViewRelease(bp.glow);
        wgpuTextureRelease(bp.glowTex);
        return;
    }
    const CompositePayload cp{strength()};
    aurora::gfx::push_custom_draw(s_compositeType, &cp, sizeof cp);
}

}  // namespace rt::gfx::bloom
