// The shader planet over the cloud layer in custom levels (terrain.h Look::orbit, PlanetFrame): an Aurora custom draw
// at the ground's marker spot, in the ground's place.
//
// One screen-covering triangle; per pixel the eye's ray against a sphere of the planet's radius whose top is the given
// height under the eye (the sums in units of the radius, so a huge planet keeps its precision at the edge). A hit is
// shaded from the map's own colours (terrain.cpp buildPlanetMap: per tile what its textures look like from far off):
// the map itself under the spot it is on, the rest of the ball from the same colours in continent-sized patches picked
// by 3D noise on the ball (no seams, no tiling), with light / dark and tint variation, an optional ocean, the weather's
// clouds drifting over it, sunlight with a night side, and an atmosphere rim; past the edge a thin atmosphere glow
// (4.5% of the radius at glow size 1), added onto the stars and sky. Against moire: the map colours are softened
// with mips picked by the pixel's footprint on the ball, and noise octaves finer than a few footprints fade out.
// Depth: the ball just in front of the stars (2e-6) and the skybox, behind every model, written, so the stars and
// the sky drawn later stay behind it; the glow writes the cleared depth (stars still show through it).
#include "../terrain.h"
#include "gx_bridge.h"
#include "mat4.h"

#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>

#include "../../../extern/aurora/lib/gx/gx.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace rt::gfx {
namespace {

struct Uniforms {
    float invProj[16];   // clip -> view (the inverse of the projection as Aurora's shaders get it), rows
    float view[12];      // world -> view, 3 rows (w unused)
    float spin[12];      // planet-local = spin x world, 3 rows (w unused)
    float cloudSpin[12];
    float shape[4];      // x the clip z / w just in front of the stars, y the height / radius, z the radius, w the map's
                         // round area / radius
    float map[4];        // the map's middle x z, its tile 0, 0 corner x z (world)
    float map2[4];       // world units a tile x z, z 1 = map colours, w the cloud cover
    float sunDir[4];     // world, towards the sun; w 1 = a sun
    float sunColor[4];   // w the night side's darkness
    float ambient[4];    // w the sunset strength
    float haze[4];       // rgb, w strength
    float ocean[4];      // rgb, w share
    float color[4];      // the plain colour; w the cleared depth (the glow's)
    float glow[4];       // x strength, y thickness (share of the radius), z > 0: the overlay pass's opacity, w the
                         // clouds' clock (seconds)
    float tint[4];       // rgb: the map colours times this (Look::tint)
    float extra[4];      // x the relief shading's strength, y the water glint's (Look::relief / glint)
};
static_assert(sizeof(Uniforms) == 400);

struct Payload {
    aurora::gfx::Range uniforms;
    u64 mapVersion;  // 0: none (the plain colour)
    u64 overlay;     // 1: the pass over the fading ground (no depth test or write)
};

const char* const kShader = R"(
struct U {
    inv_proj: mat4x4f,
    view0: vec4f, view1: vec4f, view2: vec4f,
    spin0: vec4f, spin1: vec4f, spin2: vec4f,
    cspin0: vec4f, cspin1: vec4f, cspin2: vec4f,
    shape: vec4f,
    map: vec4f,
    map2: vec4f,
    sun_dir: vec4f,
    sun_color: vec4f,
    ambient: vec4f,
    haze: vec4f,
    ocean: vec4f,
    color: vec4f,
    glow: vec4f,
    tint: vec4f,
    extra: vec4f,
};
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var map_tex: texture_2d<f32>;
@group(0) @binding(2) var map_samp: sampler;

struct VOut {
    @builtin(position) pos: vec4f,
    @location(0) ndc: vec2f,
};

@vertex
fn vs_main(@builtin(vertex_index) vi: u32) -> VOut {
    var out: VOut;
    let p = vec2f(select(-1.0, 3.0, vi == 1u), select(-1.0, 3.0, vi == 2u));
    out.ndc = p;
    out.pos = vec4f(p, u.shape.x, 1.0);
    return out;
}

// 3D value noise (hashed lattice, quintic fade) and fbm over it: on the ball's unit directions, no seams
fn hash3(p: vec3i) -> f32 {
    var h = (u32(p.x) * 0x8da6b343u) ^ (u32(p.y) * 0xd8163841u) ^ (u32(p.z) * 0xcb1ab31fu);
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    h = h ^ (h >> 16u);
    return f32(h & 0xffffffu) / 16777215.0;
}

fn vnoise3(p: vec3f) -> f32 {
    let i = vec3i(floor(p));
    let f = p - floor(p);
    let w = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    let x00 = mix(hash3(i), hash3(i + vec3i(1, 0, 0)), w.x);
    let x10 = mix(hash3(i + vec3i(0, 1, 0)), hash3(i + vec3i(1, 1, 0)), w.x);
    let x01 = mix(hash3(i + vec3i(0, 0, 1)), hash3(i + vec3i(1, 0, 1)), w.x);
    let x11 = mix(hash3(i + vec3i(0, 1, 1)), hash3(i + vec3i(1, 1, 1)), w.x);
    return mix(mix(x00, x10, w.y), mix(x01, x11, w.y), w.z);
}

// 0-1 over 4 octaves at the ball's unit direction p, the first w world units across; an octave finer than a few of
// the pixel's footprint fp (world units) fades to its mean, so far-off detail doesn't shimmer into moire
fn fbm3(p: vec3f, w: f32, fp: f32, offset: vec3f) -> f32 {
    var q = p * (u.shape.z / w) + offset;
    var wave = w;
    var amp = 0.5;
    var sum = 0.0;
    var norm = 0.0;
    for (var o = 0; o < 4; o++) {
        let keep = smoothstep(2.0 * fp, 6.0 * fp, wave);
        sum = sum + mix(0.5, vnoise3(q), keep) * amp;
        norm = norm + amp;
        amp = amp * 0.5;
        q = q * 2.07 + vec3f(23.1, 7.9, 13.7);
        wave = wave / 2.07;
    }
    return sum / norm;
}

// The planet's clouds at a spot (cloud-spin space): two sizes of noise through a slow warp, so the banks swirl and
// stretch instead of sitting as round blobs (2026-12-05 14:03: "look like giant snow patches")
fn cloud_at(pc: vec3f, fp: f32) -> f32 {
    // the shapes change slowly (the clock moves the noise itself: the warp slowest, the fine edges fastest)
    let k = u.glow.w;
    let wt = vec3f(0.011, 0.007, 0.009) * k;
    let wq = vec3f(fbm3(pc, 30000.0, fp, vec3f(3.0, 41.0, 7.0) + wt), fbm3(pc, 30000.0, fp, vec3f(19.0, 5.0, 37.0) + wt),
                   fbm3(pc, 30000.0, fp, vec3f(11.0, 29.0, 2.0) + wt)) - vec3f(0.5);
    let q = normalize(pc + wq * (16000.0 / u.shape.z));
    // (+ a fine third size: ragged, fractal edges as clouds seen from orbit; it fades under the footprint)
    return fbm3(q, 11000.0, fp, vec3f(0.0, 0.017 * k, 0.0)) * 0.55 +
           fbm3(q, 2600.0, fp, vec3f(17.0, 3.0 + 0.04 * k, 29.0)) * 0.33 +
           fbm3(q, 800.0, fp, vec3f(7.0, 23.0 + 0.09 * k, 13.0)) * 0.12;
}
// the cover here: the level's, swung by weather systems some 90000 units across (clear regions, overcast regions)
// instead of the same amount everywhere (2026-12-05 16:17: "more real")
fn cover_at(pc: vec3f, fp: f32, cover: f32) -> f32 {
    return clamp(cover + (fbm3(pc, 90000.0, fp, vec3f(41.0, 13.0, 5.0)) - 0.5) * 1.6, 0.0, 1.0);
}
// ground relief: ridged noise as heights (mountain ranges about 6000 units apart), 0..1
fn relief_at(p: vec3f, fp: f32) -> f32 {
    let r = 1.0 - abs(2.0 * fbm3(p, 6000.0, fp, vec3f(9.0, 2.0, 17.0)) - 1.0);
    return r * r;
}
// cover -> how much cloud a noise value is: x the banks (solid), y the whole (banks + thin wisps round them)
fn cloud_amount(cd: f32, cover: f32) -> vec2f {
    let thr = mix(0.6, 0.22, clamp(cover, 0.0, 1.0));
    let banks = smoothstep(thr, thr + 0.2, cd);
    let wisps = 0.35 * smoothstep(thr - 0.16, thr, cd);
    return vec2f(banks, max(banks, wisps)) * min(cover * 4.0, 1.0);
}
fn cspin_of(n: vec3f) -> vec3f {
    return normalize(vec3f(dot(u.cspin0.xyz, n), dot(u.cspin1.xyz, n), dot(u.cspin2.xyz, n)));
}

// The map's colour at a world x z (its tiles: map_tex texel per tile, softened), at a mip level
fn map_at(wxz: vec2f, lod: f32) -> vec3f {
    let dim = vec2f(textureDimensions(map_tex));
    let uv = (wxz - u.map.zw) / u.map2.xy / dim;
    return textureSampleLevel(map_tex, map_samp, uv, lod).rgb;
}

struct FOut {
    @location(0) col: vec4f,
    @builtin(frag_depth) depth: f32,
};

@fragment
fn fs_main(in: VOut) -> FOut {
    var out: FOut;
    // the eye's ray, view space, then world
    let v = vec4f(in.ndc, 0.5, 1.0) * u.inv_proj;
    let dv = normalize(v.xyz / v.w);
    let d = normalize(u.view0.xyz * dv.x + u.view1.xyz * dv.y + u.view2.xyz * dv.z);
    let spread = length(fwidth(d));  // the pixel's angle (before any discard: derivatives)
    // the sphere in units of its radius: the eye at oc = (0, 1 + h, 0) from its middle
    let h = u.shape.y;
    let b = (1.0 + h) * d.y;
    let disc = b * b - (2.0 * h + h * h);
    let t = -b - sqrt(max(disc, 0.0));
    if (disc <= 0.0 || t <= 0.0) {
        // a miss: the atmosphere's glow past the edge, by how close the ray passes (added, premultiplied)
        if (u.glow.x <= 0.0 || u.glow.y <= 0.0 || u.glow.z > 0.0) {
            discard;
        }
        // (rays going up used to be cut off: a straight edge along the horizon, 2026-12-08. Now the glow carries
        // on fading the further up the ray points, the same as just under the horizon where they meet)
        let bb = min(b, 0.0);
        let close = select(sqrt(max((1.0 + h) * (1.0 + h) - b * b, 0.0)), 1.0 + h + b, b > 0.0);
        let x = (close - 1.0) / u.glow.y;
        let m = normalize(vec3f(0.0, 1.0 + h, 0.0) - d * bb);
        var lit = 1.0;
        if (u.sun_dir.w > 0.5) {
            lit = mix(0.12, 1.0, smoothstep(-0.3, 0.3, dot(m, u.sun_dir.xyz)));
        }
        let g = u.glow.x * exp(-2.5 * max(x, 0.0)) * lit;
        if (g < 0.002) {
            discard;
        }
        out.col = vec4f(u.haze.rgb * g, 0.0);
        out.depth = u.color.w;
        return out;
    }
    let n = normalize(vec3f(0.0, 1.0 + h, 0.0) + d * t);
    let R = u.shape.z;
    // the pixel's footprint on the ground (world units), wider where the ball is seen edge on
    let fp = max(t * R * spread / max(dot(n, -d), 0.08), 1.0);
    let max_lod = f32(textureNumLevels(map_tex) - 1u);
    let lod = clamp(log2(fp / u.map2.x), 0.0, max_lod);
    // planet-local: the map's middle is +y
    let p = normalize(vec3f(dot(u.spin0.xyz, n), dot(u.spin1.xyz, n), dot(u.spin2.xyz, n)));
    // the spot's world x z, as an arc from the map's middle
    let th = acos(clamp(p.y, -1.0, 1.0));
    let side = length(p.xz);
    let dir = select(vec2f(1.0, 0.0), p.xz / max(side, 1e-6), side > 1e-6);
    let wxz = u.map.xy + dir * th * R;
    var base = u.color.rgb;
    var on_map = 0.0;
    if (u.map2.z > 0.5) {
        // away from the map: the map's colours at points picked by slow noise (continents about 40000 units across)
        let s = vec2f(fbm3(p, 40000.0, fp, vec3f(0.0)), fbm3(p, 40000.0, fp, vec3f(17.0, 9.0, 4.0)));
        let dim = vec2f(textureDimensions(map_tex));
        let at = u.map.zw + clamp((s - vec2f(0.5)) * 2.5 + vec2f(0.5), vec2f(0.05), vec2f(0.95)) * dim * u.map2.xy;
        // (the picked spot sweeps over the map many times faster than the ball turns: its colours well blurred)
        let far_col = map_at(at, clamp(lod + 4.0, 4.5, max_lod));
        // the map itself where it is (its round area), fading into the picked colours round its edge
        let r = th * R / max(u.shape.w * R, 1.0);
        on_map = 1.0 - smoothstep(0.75, 1.0, r);
        base = mix(far_col, map_at(wxz, lod), on_map) * u.tint.rgb;
    }
    // continent-sized light / dark and tint patches (not on the map itself)
    let n1 = fbm3(p, 24000.0, fp, vec3f(0.0));
    let n2 = fbm3(p, 7000.0, fp, vec3f(31.0, 57.0, 11.0));
    let varied = base * mix(0.72, 1.22, n1) * mix(vec3f(0.9, 1.03, 1.06), vec3f(1.08, 1.0, 0.88), n2);
    base = mix(varied, base, on_map * 0.7);
    var sea = 0.0;
    if (u.ocean.w > 0.0) {
        sea = smoothstep(u.ocean.w - 0.03, u.ocean.w + 0.03, 1.0 - fbm3(p, 30000.0, fp, vec3f(5.0, 11.0, 3.0))) * (1.0 - on_map);
        base = mix(base, u.ocean.rgb, sea);
    }
    // sunlight, the night side darker than the ambient alone (sun_color.w)
    var sun_up = 1.0;
    var light = u.ambient.rgb;
    if (u.sun_dir.w > 0.5) {
        sun_up = dot(n, u.sun_dir.xyz);
        light = u.ambient.rgb * mix(1.0 - u.sun_color.w, 1.0, smoothstep(-0.25, 0.2, sun_up)) +
                u.sun_color.rgb * max(sun_up, 0.0);
    }
    var col = base * min(light, vec3f(1.0));
    // the ground's relief lit by the sun: slopes facing it brighter, the far sides of ranges darker (land only)
    if (u.sun_dir.w > 0.5 && sea < 0.99) {
        let up_ref = select(vec3f(0.0, 1.0, 0.0), vec3f(1.0, 0.0, 0.0), abs(p.y) > 0.9);
        let t1 = normalize(cross(p, up_ref));
        let t2 = cross(p, t1);
        let e = max(fp * 1.5, 400.0) / R;
        let h0 = relief_at(p, fp);
        let g = vec2f(relief_at(normalize(p + t1 * e), fp) - h0, relief_at(normalize(p + t2 * e), fp) - h0) * (1500.0 / (e * R));
        // the sun along the ground, in the same (planet-local) frame
        let sl = normalize(vec3f(dot(u.spin0.xyz, u.sun_dir.xyz), dot(u.spin1.xyz, u.sun_dir.xyz), dot(u.spin2.xyz, u.sun_dir.xyz)));
        let toward = dot(g, vec2f(dot(sl, t1), dot(sl, t2)));
        let shade = clamp(1.0 + toward * 0.8 * u.extra.x, max(1.0 - 0.45 * u.extra.x, 0.05), 1.0 + 0.3 * u.extra.x);
        col = col * mix(1.0, shade, (1.0 - sea) * mix(1.0, 0.6, on_map) * smoothstep(-0.05, 0.2, sun_up));
    }
    // the sun's glint on water
    if (u.sun_dir.w > 0.5 && sea > 0.01) {
        let spec = pow(max(dot(reflect(d, n), u.sun_dir.xyz), 0.0), 180.0);
        col = col + u.sun_color.rgb * spec * sea * 0.8 * u.extra.y;
    }
    let day = select(1.0, mix(1.0 - u.sun_color.w, 1.0, smoothstep(-0.25, 0.2, sun_up)), u.sun_dir.w > 0.5);
    // the clouds: the weather's cover, drifting (their own spin). Lit from the sun's side: a second look a little
    // towards the sun gives both the shadow they cast on the ground and their own shaded far sides
    // (a height-field relief look was tried 2026-12-05 14:1x and reverted: "they just look like solid rocks")
    let cover = u.map2.w;
    if (cover > 0.001) {
        let pc = cspin_of(n);
        let cov = cover_at(pc, fp, cover);
        let cd = cloud_at(pc, fp);
        let amt = cloud_amount(cd, cov);
        var shade = 1.0;
        if (u.sun_dir.w > 0.5) {
            let along = u.sun_dir.xyz - n * dot(n, u.sun_dir.xyz);
            let cds = cloud_at(cspin_of(normalize(n + along * 0.006)), fp);
            let shadow = cloud_amount(cds, cov).y;
            col = col * (1.0 - 0.45 * shadow * smoothstep(-0.1, 0.3, sun_up));
            shade = clamp(0.8 + (cd - cds) * 3.5, 0.5, 1.1);
        }
        let lit = select(1.0, smoothstep(-0.3, 0.25, sun_up), u.sun_dir.w > 0.5);
        let tone = mix(vec3f(0.74, 0.79, 0.88), vec3f(0.97, 0.97, 0.98), amt.x);
        let cloud_col = tone * shade * mix(0.08, 1.0, lit) * max(day, 0.08);
        col = mix(col, cloud_col, amt.y * mix(0.55, 0.92, amt.x));
    }
    // the atmosphere: a glow where the ball is seen edge on (orange at the day / night line), a thin veil on the day side
    if (u.haze.w > 0.0) {
        let facing = max(dot(n, -d), 0.0);
        let rim = pow(1.0 - facing, 3.0) * u.haze.w * mix(0.15, 1.0, smoothstep(-0.3, 0.3, sun_up));
        let dusk = clamp(1.0 - abs(sun_up) / 0.3, 0.0, 1.0) * u.ambient.w;
        let rim_col = mix(u.haze.rgb, vec3f(1.0, 0.5, 0.24), dusk);
        col = mix(col, rim_col, clamp(rim, 0.0, 1.0));
        // the air between: thicker the more edge on the ground is seen (a longer path through the atmosphere), blue
        // and lit on the day side, the far ground going pale towards the limb as in photos from orbit
        let path = 1.0 / max(facing, 0.06);
        let air = (1.0 - exp(-0.09 * path)) * u.haze.w;
        let sky_lit = u.haze.rgb * mix(0.12, 1.0, smoothstep(-0.2, 0.3, sun_up));
        col = mix(col, sky_lit, clamp(air, 0.0, 0.85));
    }
    // (the overlay pass over the fading ground: premultiplied at its opacity)
    let o = select(1.0, u.glow.z, u.glow.z > 0.0);
    out.col = vec4f(col * o, o);
    out.depth = in.pos.z;
    return out;
}
)";

aurora::gfx::DrawTypeId s_type = aurora::gfx::InvalidDrawType;

std::mutex s_latestLock;
std::shared_ptr<const PlanetMap> s_latest;  // the newest map colours, for the render worker to upload

// ---- render worker ------------------------------------------------------------------------------------------------
struct Pipe {
    wgpu::RenderPipeline pipeline;
    wgpu::BindGroupLayout bgl;
};
wgpu::Texture s_mapTex;
wgpu::TextureView s_mapView;
u64 s_mapVersion = ~0ull;
wgpu::Sampler s_samp;

void uploadMap(const aurora::gfx::DrawContext& ctx, u64 version) {
    if (!s_samp) {
        const wgpu::SamplerDescriptor sd{.label = "planet map",
                                         .magFilter = wgpu::FilterMode::Linear,
                                         .minFilter = wgpu::FilterMode::Linear,
                                         .mipmapFilter = wgpu::MipmapFilterMode::Linear};
        s_samp = ctx.device.CreateSampler(&sd);
    }
    if (s_mapView && s_mapVersion == version) return;
    std::shared_ptr<const PlanetMap> m;
    if (version) {
        std::lock_guard lock(s_latestLock);
        if (s_latest && s_latest->version == version) m = s_latest;
    }
    if (!m && s_mapView && s_mapVersion == 0) return;
    const u32 grey = 0xFF808080u;
    const u32 w = m ? m->w : 1, h = m ? m->h : 1, mips = m ? std::max(1u, m->mips) : 1;
    const wgpu::TextureDescriptor td{
        .label = "planet map",
        .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst,
        .dimension = wgpu::TextureDimension::e2D,
        .size = {w, h, 1},
        .format = wgpu::TextureFormat::RGBA8Unorm,
        .mipLevelCount = mips,
    };
    s_mapTex = ctx.device.CreateTexture(&td);
    s_mapView = s_mapTex.CreateView();
    const u8* src = m ? m->rgba.data() : reinterpret_cast<const u8*>(&grey);
    size_t left = m ? m->rgba.size() : 4;
    u32 mw = w, mh = h;
    for (u32 l = 0; l < mips; l++) {
        const size_t bytes = size_t(mw) * mh * 4;
        if (bytes > left) break;
        const wgpu::TexelCopyTextureInfo dst{.texture = s_mapTex, .mipLevel = l};
        const wgpu::TexelCopyBufferLayout layout{.bytesPerRow = mw * 4, .rowsPerImage = mh};
        const wgpu::Extent3D size{mw, mh, 1};
        ctx.queue.WriteTexture(&dst, src, bytes, &layout, &size);
        src += bytes, left -= bytes;
        mw = std::max(1u, mw / 2), mh = std::max(1u, mh / 2);
    }
    s_mapVersion = m ? version : 0;
}

void draw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
          void*) {
    if (size != sizeof(Payload)) return;
    Payload p;
    memcpy(&p, payload, sizeof p);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount) return;
    uploadMap(ctx, p.mapVersion);
    static std::unordered_map<u64, Pipe> pipes;
    Pipe& pp = pipes[layout.key * 2 + (p.overlay ? 1 : 0)];
    if (!pp.pipeline) {
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "planet"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        const auto frag = wgpu::ShaderStage::Fragment;
        const wgpu::BindGroupLayoutEntry entries[3] = {
            {.binding = 0,
             .visibility = wgpu::ShaderStage::Vertex | frag,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(Uniforms)}},
            {.binding = 1,
             .visibility = frag,
             .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 2, .visibility = frag, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
        };
        const wgpu::BindGroupLayoutDescriptor bd{.label = "planet", .entryCount = 3, .entries = entries};
        pp.bgl = ctx.device.CreateBindGroupLayout(&bd);
        const wgpu::PipelineLayoutDescriptor pld{.label = "planet", .bindGroupLayoutCount = 1, .bindGroupLayouts = &pp.bgl};
        const wgpu::PipelineLayout pl = ctx.device.CreatePipelineLayout(&pld);
        // premultiplied: the ball opaque (alpha 1), the glow added (alpha 0)
        const wgpu::BlendState over{
            .color = {.operation = wgpu::BlendOperation::Add,
                      .srcFactor = wgpu::BlendFactor::One,
                      .dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha},
            .alpha = {.operation = wgpu::BlendOperation::Add,
                      .srcFactor = wgpu::BlendFactor::One,
                      .dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha}};
        std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
        for (u32 i = 0; i < layout.colorAttachmentCount; i++) {
            const bool scene = i == aurora::gfx::SceneColorAttachmentIndex;
            targets[i] = {.format = layout.colorAttachments[i].format,
                          .blend = scene ? &over : nullptr,
                          .writeMask = scene ? wgpu::ColorWriteMask::All : wgpu::ColorWriteMask::None};
        }
        const wgpu::FragmentState fs{
            .module = module, .entryPoint = "fs_main", .targetCount = layout.colorAttachmentCount, .targets = targets.data()};
        const wgpu::DepthStencilState ds{
            .format = layout.depthStencilFormat,
            .depthWriteEnabled = !p.overlay,
            .depthCompare = p.overlay                        ? wgpu::CompareFunction::Always
                            : aurora::gfx::uses_reversed_z() ? wgpu::CompareFunction::GreaterEqual
                                                             : wgpu::CompareFunction::LessEqual};
        const wgpu::RenderPipelineDescriptor rd{
            .label = "planet",
            .layout = pl,
            .vertex = {.module = module, .entryPoint = "vs_main"},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList, .cullMode = wgpu::CullMode::None},
            .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
            .multisample = {.count = layout.sampleCount},
            .fragment = &fs,
        };
        pp.pipeline = ctx.device.CreateRenderPipeline(&rd);
    }
    const wgpu::BindGroupEntry bge[3] = {
        {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(Uniforms)},
        {.binding = 1, .textureView = s_mapView},
        {.binding = 2, .sampler = s_samp},
    };
    const wgpu::BindGroupDescriptor bgd{.label = "planet", .layout = pp.bgl, .entryCount = 3, .entries = bge};
    const wgpu::BindGroup bg = ctx.device.CreateBindGroup(&bgd);
    pass.SetPipeline(pp.pipeline);
    pass.SetBindGroup(0, bg);
    pass.Draw(3);
}

}  // namespace

void planetDraw(const PlanetFrame& f, const float ambient[3], const float sun[3]) {
    if (f.radius <= 0.f || f.height <= 0.f || (aurora::gfx::is_offscreen() && !secondView())) return;
    const auto& gx = aurora::gx::g_gxState;
    if (gx.projType != GX_PERSPECTIVE) return;
    if (s_type == aurora::gfx::InvalidDrawType) s_type = aurora::gfx::register_draw_type({.label = "planet", .draw = draw});
    if (f.map) {
        std::lock_guard lock(s_latestLock);
        if (s_latest != f.map) s_latest = f.map;
    }
    Uniforms u{};
    // the projection as Aurora's own vertex shaders get it (as terrain_draw.cpp), inverted
    auto proj = gx.proj;
    if constexpr (aurora::gx::UseReversedZ) proj.m2 = proj.m2 * aurora::Vec4<float>{-1.f, -1.f, -1.f, -1.f};
    else proj.m2 = proj.m2 + proj.m3;
    aurora::gx::apply_widescreen_scale(proj);
    float pm[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) pm[r * 4 + c] = proj[r][c];
    if (!invert4(pm, u.invProj)) return;
    for (int r = 0; r < 3; r++)
        for (int c = 0; c < 3; c++) {
            u.view[r * 4 + c] = f.view[r * 4 + c];
            u.spin[r * 4 + c] = f.spin[r * 3 + c];
            u.cloudSpin[r * 4 + c] = f.cloudSpin[r * 3 + c];
        }
    // the depth just in front of the stars (2e-6, stars_draw.cpp), the viewport's depth range undone
    const auto& vp = gx.logicalViewport;
    const float off = aurora::gx::UseReversedZ ? 1.f - vp.zfar : vp.znear, range = vp.zfar - vp.znear;
    const float target = aurora::gx::UseReversedZ ? 5e-6f : 1.f - 5e-6f;
    u.shape[0] = std::abs(range) > 1e-6f ? (target - off) / range : target;
    u.shape[1] = f.height / f.radius;
    u.shape[2] = f.radius;
    u.shape[3] = f.mapRadius / f.radius;
    u.map[0] = f.mapCentre[0], u.map[1] = f.mapCentre[1], u.map[2] = f.mapOrigin[0], u.map[3] = f.mapOrigin[1];
    u.map2[0] = std::max(f.tileSize[0], 1e-3f), u.map2[1] = std::max(f.tileSize[1], 1e-3f);
    u.map2[2] = f.map && f.map->w && f.map->h ? 1.f : 0.f;
    u.map2[3] = f.cover;
    for (int i = 0; i < 3; i++) {
        u.sunDir[i] = f.sunDir[i];
        u.sunColor[i] = sun[i];
        u.ambient[i] = ambient[i];
        u.haze[i] = f.hazeColor[i];
        u.ocean[i] = f.oceanColor[i];
        u.color[i] = f.color[i];
        u.tint[i] = f.tint[i];
    }
    u.sunDir[3] = f.hasSun ? 1.f : 0.f;
    u.sunColor[3] = f.night;
    u.ambient[3] = f.sunset;
    u.haze[3] = f.haze;
    u.ocean[3] = f.ocean;
    u.color[3] = aurora::gx::UseReversedZ ? 0.f : 1.f;
    u.glow[0] = f.glow, u.glow[1] = f.glowWidth, u.glow[2] = std::clamp(f.overlay, 0.f, 1.f), u.glow[3] = f.cloudTime;
    u.extra[0] = f.relief, u.extra[1] = f.glint, u.extra[2] = 0.f, u.extra[3] = 0.f;
    const aurora::gfx::Range r = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&u), sizeof u);
    if (!r.size) return;
    const Payload p{r, u.map2[2] > 0.5f ? f.map->version : 0, f.overlay > 0.f ? 1u : 0u};
    aurora::gfx::push_custom_draw(s_type, &p, sizeof p);
}

}  // namespace rt::gfx
