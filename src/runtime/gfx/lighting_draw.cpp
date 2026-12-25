// The lighting engine's GPU side (lighting.h): at the bridge's marker, copy the frame (colour, depth, normals), draw the
// sun's shadow maps (the models of this pass seen from the sun, two cascades), make the god rays (compute, quarter size),
// then darken what lies in shadow and add the dynamic lights and the rays onto the picture (a full-screen custom draw).
// Game thread: lightingDraw (pushes the work); Aurora's render worker: the encoder task and the custom draw.
//
// Positions come back from the depth copy: the pixel's place in the world's viewport (Aurora's render viewport) and its
// depth (undoing the viewport's depth range that Aurora's vertex shaders apply, patch 0006) through the inverse of the
// projection as Aurora's shaders get it (reversed Z, widescreen: as terrain_draw.cpp builds it). That is Aurora's eye
// space, the space the game's position matrices draw in, so the lights (lighting.cpp: the view's world -> view matrix)
// land where the models are.
#include "../lighting.h"
#include "lightbuf.h"
#include "../gfx_settings.h"
#include "../lua_core.h"

#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>

#include "../../../extern/aurora/lib/gx/fifo.hpp"
#include "../../../extern/aurora/lib/gx/gx.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace rt::gfx {
namespace {

constexpr u32 kMaxLights = 256;

// --- the shaders -----------------------------------------------------------------------------------------------------

// The light pass: a full-screen triangle added onto the picture
const char* kLightShader = R"(
struct U {
    inv_proj: mat4x4f,  // clip -> view (rows; v * m)
    vp: vec4f,          // the world's viewport in target pixels: x y w h
    depth: vec4f,       // x y: stored depth = x + (z / w) y; z: 1 = reversed Z; w: 1 = the normal copy is there
    amb: vec4f,         // w: the number of lights
    params: vec4f,      // x strength, y debug view, z the light a black surface still takes, w the most light a pixel takes
    rays: vec4f,        // rgb: the sun's colour x the rays' strength; w: 1 = god rays on
    sky: vec4f,         // x: the stored depth past which a pixel is sky (the game's sky dome, a skybox, nothing drawn)
                        // y: how many small ships' hulls follow the lights in their list (a: the sphere)
    shadow: array<vec4f, 6>,  // per cascade 3 rows from view space: the map's x, y (-1..1) and depth (0 near the sun)
    shadow_info: vec4f,  // x: 1 = shadows on, y: cascade 0's far end, z: how far shadows reach, w: their strength
    shadow_bias: vec4f,  // x y: a map texel in world units (cascade 0, 1); z w: the depth bias (cascade 0, 1)
    sun_dir: vec4f,      // xyz: towards the sun (view space)
    sun_col: vec4f,      // rgb: the sun's colour (through the level's light filter)
    proj: mat4x4f,       // view -> clip (rows; v * m)
};
struct Light {
    a: vec4f,    // xyz the point (a line's one end), w the radius
    b: vec4f,    // xyz a line's other end, w: 1 = a line, 2 = an engine glow (a point that a hull in the way blocks;
                 // z 1: a small ship's, which lights no small ship), 3 = a spot (xyz its direction x (1 + its cone's cos))
    col: vec4f,  // rgb, w intensity
};
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var<storage, read> lights: array<Light>;
@group(0) @binding(2) var depth_tex: texture_2d<f32>;
@group(0) @binding(3) var normal_tex: texture_2d<f32>;
@group(0) @binding(4) var color_tex: texture_2d<f32>;
@group(0) @binding(5) var rays_tex: texture_2d<f32>;
@group(0) @binding(6) var samp: sampler;
@group(0) @binding(7) var shadow_tex: texture_depth_2d_array;
@group(0) @binding(8) var shadow_samp: sampler_comparison;

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], 0.0, 1.0);
}

// how much of the sun reaches a point: 1 lit, 0 in a model's shadow (3 x 3 samples of the cascade's map)
fn shadow_term(pos: vec3f, n: vec3f) -> f32 {
    if (u.shadow_info.x < 0.5) { return 1.0; }
    let dist = -pos.z;
    if (dist < 0.0 || dist > u.shadow_info.z) { return 1.0; }
    var c = 0u;
    if (dist > u.shadow_info.y) { c = 1u; }
    let texel = select(u.shadow_bias.x, u.shadow_bias.y, c == 1u);
    let bias = select(u.shadow_bias.z, u.shadow_bias.w, c == 1u);
    // pushed off the surface along its normal and towards the sun (no self-shadowing acne)
    let q = pos + n * (texel * 1.5) + u.sun_dir.xyz * (texel * 0.5);
    let rx = u.shadow[c * 3u];
    let ry = u.shadow[c * 3u + 1u];
    let rz = u.shadow[c * 3u + 2u];
    let sx = dot(rx.xyz, q) + rx.w;
    let sy = dot(ry.xyz, q) + ry.w;
    let sz = dot(rz.xyz, q) + rz.w;
    if (abs(sx) > 0.999 || abs(sy) > 0.999 || sz > 1.0) { return 1.0; }
    let uv = vec2f(sx * 0.5 + 0.5, 0.5 - sy * 0.5);
    let ts = 1.0 / f32(textureDimensions(shadow_tex).x);
    var sum = 0.0;
    for (var j = -1; j <= 1; j = j + 1) {
        for (var i = -1; i <= 1; i = i + 1) {
            sum = sum + textureSampleCompareLevel(shadow_tex, shadow_samp, uv + vec2f(f32(i), f32(j)) * ts, c, sz - bias);
        }
    }
    let fade = smoothstep(0.85, 1.0, dist / u.shadow_info.z);
    return mix(sum / 9.0, 1.0, fade);
}

// what the shadow leaves of a pixel the game lit itself (ambient + sun x N.L, per vertex): (ambient + sun x N.L x s) /
// (ambient + sun x N.L), by brightness, at the shadows' strength. The ambient is taken as at least 40% of the sun
// (the sky's light: the game's own ambient register is often near black, which made shadows black and divided by ~0)
fn shadow_factor(n: vec3f, s: f32) -> f32 {
    if (s >= 0.999) { return 1.0; }
    let w = vec3f(0.3, 0.59, 0.11);
    let ndl = clamp(dot(n, u.sun_dir.xyz), 0.0, 1.0);
    let sun = dot(u.sun_col.rgb, w);
    let a = max(dot(u.amb.rgb, w), 0.4 * sun) + 0.02;
    let l = sun * ndl;
    let f = (a + l * s) / (a + l);
    return clamp(mix(1.0, f, u.shadow_info.w), 0.0, 1.0);
}

fn is_sky(d: f32) -> bool {
    if (u.depth.z > 0.5) { return d <= u.sky.x; }
    return d >= u.sky.x;
}

// the view-space position at a pixel; w 0 = sky (nothing drawn there)
fn view_pos(ip: vec2i) -> vec4f {
    let d = textureLoad(depth_tex, ip, 0).r;
    if (is_sky(d)) { return vec4f(0.0); }
    let p = vec2f(ip) + 0.5;
    let ndc = vec3f((p.x - u.vp.x) / u.vp.z * 2.0 - 1.0, 1.0 - (p.y - u.vp.y) / u.vp.w * 2.0,
                    (d - u.depth.x) / u.depth.y);
    let v = vec4f(ndc, 1.0) * u.inv_proj;
    if (abs(v.w) < 1e-12) { return vec4f(0.0); }
    return vec4f(v.xyz / v.w, 1.0);
}

// is something drawn between pos and a point light at lp? Screen-space: a few steps along the way, each projected onto
// the depth copy; a surface nearer the camera than the step (by less than a hull's thickness) blocks it. Only what is
// on screen can block (a ship's far side, the ground under it)
fn in_viewport(p: vec2f) -> bool {
    return p.x >= u.vp.x && p.y >= u.vp.y && p.x < u.vp.x + u.vp.z && p.y < u.vp.y + u.vp.w;
}

fn light_blocked(pos: vec3f, n: vec3f, lp: vec3f, dims: vec2i) -> bool {
    let start = pos + n * 1.5;
    let span = lp - start;
    let len = length(span);
    if (len < 4.0) { return false; }
    for (var k = 1u; k <= 8u; k = k + 1u) {
        let q = start + span * (f32(k) / 9.0 * 0.92);
        let c = vec4f(q, 1.0) * u.proj;
        if (c.w <= 1e-4) { continue; }
        let ndc = c.xy / c.w;
        let px = vec2f(u.vp.x + (ndc.x * 0.5 + 0.5) * u.vp.z, u.vp.y + (0.5 - ndc.y * 0.5) * u.vp.w);
        if (!in_viewport(px) || px.x >= f32(dims.x) || px.y >= f32(dims.y)) { continue; }
        let s = view_pos(vec2i(px));
        if (s.w == 0.0) { continue; }
        let gap = s.z - q.z;  // > 0: the surface there is nearer the camera than the step
        let bias = 2.0 + 0.004 * abs(q.z);
        if (gap > bias && gap < max(60.0, len * 0.5)) { return true; }
    }
    return false;
}

// a face normal from the depth (no normal copy, or a pixel without one): the neighbour on the same surface (the one
// nearer in depth) on each side
fn depth_normal(ip: vec2i, pos: vec3f, dims: vec2i) -> vec3f {
    let r = view_pos(min(ip + vec2i(1, 0), dims - 1));
    let l = view_pos(max(ip - vec2i(1, 0), vec2i(0)));
    let dn = view_pos(min(ip + vec2i(0, 1), dims - 1));
    let up = view_pos(max(ip - vec2i(0, 1), vec2i(0)));
    var dx = r.xyz - pos;
    if (r.w == 0.0 || (l.w != 0.0 && abs(l.z - pos.z) < abs(r.z - pos.z))) { dx = pos - l.xyz; }
    var dy = dn.xyz - pos;
    if (dn.w == 0.0 || (up.w != 0.0 && abs(up.z - pos.z) < abs(dn.z - pos.z))) { dy = pos - up.xyz; }
    if ((r.w == 0.0 && l.w == 0.0) || (dn.w == 0.0 && up.w == 0.0)) { return normalize(-pos); }
    var n = cross(dx, dy);
    if (dot(n, n) < 1e-20) { return normalize(-pos); }
    n = normalize(n);
    if (dot(n, -pos) < 0.0) { n = -n; }
    return n;
}

@fragment
fn fs_main(@builtin(position) fp: vec4f) -> @location(0) vec4f {
    let dims = vec2i(textureDimensions(depth_tex));
    let ip = clamp(vec2i(fp.xy), vec2i(0), dims - 1);
    // only this pass's part of the picture (the game draws a frame in two parts, each in its own viewport): a pixel of
    // the other part was lit by its own pass, and its depth belongs to that pass's view (the second, fainter shadow)
    if (!in_viewport(fp.xy)) { discard; }
    let dbg = u32(u.params.y + 0.5);
    var out = vec3f(0.0);
    if (u.rays.w > 0.5 && dbg == 0u) {
        out = out + textureSampleLevel(rays_tex, samp, (vec2f(ip) + 0.5) / vec2f(dims), 0.0).rgb * u.rays.rgb;
    }
    let vp = view_pos(ip);
    if (vp.w == 0.0) {
        if (dbg != 0u) { return vec4f(0.0, 0.0, 0.0, 1.0); }
        return vec4f(out, 1.0);
    }
    let pos = vp.xyz;
    // a pixel drawn without normals (the ground: terrain_draw.cpp writes colour only) takes a face normal from the depth
    var n = vec3f(0.0, 0.0, 1.0);
    var have_n = false;
    if (u.depth.w > 0.5) {
        let nt = textureLoad(normal_tex, ip, 0);
        if (nt.a > 0.5) {
            n = normalize(nt.xyz * 2.0 - 1.0);
            have_n = true;
        }
    }
    if (!have_n) { n = depth_normal(ip, pos, dims); }
    var acc = vec3f(0.0);
    let count = u32(u.amb.w);
    var on_small_ship = false;
    for (var i = count; i < count + u32(u.sky.y); i = i + 1u) {
        let od = pos - lights[i].a.xyz;
        if (dot(od, od) < lights[i].a.w * lights[i].a.w) { on_small_ship = true; break; }
    }
    for (var i = 0u; i < count; i = i + 1u) {
        let l = lights[i];
        var lp = l.a.xyz;
        let is_line = l.b.w > 0.5 && l.b.w < 1.5;
        let is_spot = l.b.w > 2.5;
        if (is_line) {  // a line light: the nearest point of the segment
            let ab = l.b.xyz - l.a.xyz;
            let t = clamp(dot(pos - l.a.xyz, ab) / max(dot(ab, ab), 1e-4), 0.0, 1.0);
            lp = l.a.xyz + ab * t;
        }
        let dv = lp - pos;
        let d2 = dot(dv, dv);
        let r = l.a.w;
        if (d2 >= r * r) { continue; }
        let dist = sqrt(d2);
        let x = 1.0 - dist / r;
        let ndl = dot(n, dv / max(dist, 1e-3));
        var facing = clamp(ndl, 0.0, 1.0);
        if (is_line) {
            // a bolt's streak wraps a little round what it passes (it is long and bright, and moves)
            facing = clamp((ndl + 0.3) / 1.3, 0.0, 1.0);
        } else {
            // a point light (an engine, an explosion): only the side facing it; an engine's not through what is in the
            // way (its own hull: the far side, the ground under the ship)
            if (facing <= 0.0) { continue; }
            if (on_small_ship && l.b.w > 1.5 && !is_spot && l.b.z > 0.5) { continue; }
            if (l.b.w > 1.5 && !is_spot && light_blocked(pos, n, lp, dims)) { continue; }
        }
        if (is_spot) {
            // a spot (a ship's lamp, a searchlight): only inside its cone, full in the middle, fading out to the edge
            let bl = length(l.b.xyz);
            let outer = bl - 1.0;
            let c = dot(-dv / max(dist, 1e-3), l.b.xyz / bl);
            if (c <= outer) { continue; }
            var cone_k = smoothstep(outer, outer + (1.0 - outer) * 0.7, c);
            // the lamp's own hull right round it stays dark (a few units: the nose it sits on)
            cone_k = cone_k * smoothstep(1.0, 4.0, dist);
            // a lamp is mostly reach: falloff (1 - d / r) rather than squared, so it carries
            acc = acc + l.col.rgb * (l.col.w * x * cone_k * facing);
            continue;
        }
        acc = acc + l.col.rgb * (l.col.w * x * x * facing);
    }
    acc = min(acc, vec3f(u.params.w));
    if (dbg == 1u) {
        let t = clamp(-pos.z / 6000.0, 0.0, 1.0);
        return vec4f(vec3f(1.0 - sqrt(t)), 1.0);
    }
    if (dbg == 2u) { return vec4f(n * 0.5 + 0.5, 1.0); }
    if (dbg == 3u) { return vec4f(acc * 0.5, 1.0); }
    let sh = shadow_term(pos, n);
    if (dbg == 4u) {  // the shadow term; the far cascade tinted blue, past the shadows' reach dark red
        if (u.shadow_info.x < 0.5 || -pos.z > u.shadow_info.z) { return vec4f(0.25, 0.0, 0.0, 1.0); }
        if (-pos.z > u.shadow_info.y) { return vec4f(sh * 0.8, sh * 0.85, sh, 1.0); }
        return vec4f(vec3f(sh), 1.0);
    }
    // the surface's own colour, roughly: the picture undone by the scene's ambient (a night scene's dark ground still
    // shows its colour under a bolt), at least params.z (a black hull still catches a little)
    let col = textureLoad(color_tex, ip, 0).rgb;
    let albedo = clamp(col / max(u.amb.rgb + vec3f(0.1), vec3f(0.25)), vec3f(u.params.z), vec3f(1.0));
    out = out + albedo * acc * u.params.x;
    // the blend: picture x alpha + out (the shadow darkens what the game drew, then the lights and rays add)
    return vec4f(out, shadow_factor(n, sh));
}
)";

// The god rays (compute): mask = the sky's colour near the sun (quarter size), then rays = the mask blurred outward
// from the sun's spot
const char* kRaysShader = R"(
struct R {
    sun: vec4f,   // xy the sun's spot (target uv), z how far a ray reaches (share of the way to the sun), w the decay
    info: vec4f,  // x: 1 = reversed Z, y: the mask's falloff around the sun, z: the target's aspect (w / h), w: the sky's depth (as U.sky.x)
};
@group(0) @binding(0) var<uniform> r: R;
@group(0) @binding(1) var depth_tex: texture_2d<f32>;
@group(0) @binding(2) var color_tex: texture_2d<f32>;
@group(0) @binding(3) var dst: texture_storage_2d<rgba16float, write>;
@group(0) @binding(4) var src: texture_2d<f32>;
@group(0) @binding(5) var samp: sampler;

fn sky_colour(ip: vec2i) -> vec3f {
    let d = textureLoad(depth_tex, ip, 0).r;
    var sky = d >= r.info.w;
    if (r.info.x > 0.5) { sky = d <= r.info.w; }
    if (!sky) { return vec3f(0.0); }
    return textureLoad(color_tex, ip, 0).rgb;
}

@compute @workgroup_size(8, 8)
fn mask(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(dst);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let full = vec2i(textureDimensions(depth_tex));
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size);
    let c = vec2i(uv * vec2f(full));
    var s = vec3f(0.0);
    s = s + sky_colour(clamp(c + vec2i(-1, -1), vec2i(0), full - 1));
    s = s + sky_colour(clamp(c + vec2i(1, -1), vec2i(0), full - 1));
    s = s + sky_colour(clamp(c + vec2i(-1, 1), vec2i(0), full - 1));
    s = s + sky_colour(clamp(c + vec2i(1, 1), vec2i(0), full - 1));
    s = s * 0.25;
    let dd = (uv - r.sun.xy) * vec2f(r.info.z, 1.0);
    let fall = exp(-dot(dd, dd) * r.info.y);
    // only the bright part of the sky makes rays (a dark night sky or space gives none but the sun itself)
    let lum = dot(s, vec3f(0.3, 0.59, 0.11));
    let bright = smoothstep(0.25, 0.9, lum);
    textureStore(dst, vec2i(id.xy), vec4f(s * bright * fall, 1.0));
}

@compute @workgroup_size(8, 8)
fn blur(@builtin(global_invocation_id) id: vec3u) {
    let size = textureDimensions(dst);
    if (id.x >= size.x || id.y >= size.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(size);
    let steps = 64;
    let delta = (uv - r.sun.xy) * r.sun.z / f32(steps);
    var c = uv;
    var w = 1.0;
    var sum = vec3f(0.0);
    var wsum = 0.0;
    for (var i = 0; i < steps; i = i + 1) {
        sum = sum + textureSampleLevel(src, samp, c, 0.0).rgb * w;
        wsum = wsum + w;
        w = w * r.sun.w;
        c = c - delta;
    }
    textureStore(dst, vec2i(id.xy), vec4f(sum / max(wsum, 1e-4), 1.0));
}
)";

// The sun's shadow maps: the captured triangles (view space) into one cascade's depth, depth clamped (a caster nearer
// the sun than the map's range still casts)
const char* kShadowShader = R"(
struct S {
    x: vec4f,
    y: vec4f,
    z: vec4f,
};
@group(0) @binding(0) var<uniform> s: S;

@vertex
fn vs_main(@location(0) p: vec3f) -> @builtin(position) vec4f {
    let z = clamp(dot(s.z.xyz, p) + s.z.w, 0.0, 1.0);
    return vec4f(dot(s.x.xyz, p) + s.x.w, dot(s.y.xyz, p) + s.y.w, z, 1.0);
}
)";
// The same from the stored meshes (lighting.h ShadowCasters): an instance is a chunk of 32 triangles, the ones past its
// count folded away
const char* kShadowStoreShader = R"(
struct S {
    x: vec4f,
    y: vec4f,
    z: vec4f,
    reach2: f32,
    mtx_at: u32,
};
@group(0) @binding(0) var<uniform> s: S;
@group(0) @binding(1) var<storage, read> tris: array<f32>;
@group(0) @binding(2) var<storage, read> pass_data: array<vec4u>;

fn corner(i: u32, m: u32) -> vec3f {
    let p = vec4f(tris[i * 3u], tris[i * 3u + 1u], tris[i * 3u + 2u], 1.0);
    return vec3f(dot(bitcast<vec4f>(pass_data[m]), p), dot(bitcast<vec4f>(pass_data[m + 1u]), p),
                 dot(bitcast<vec4f>(pass_data[m + 2u]), p));
}

@vertex
fn vs_main(@builtin(vertex_index) v: u32, @builtin(instance_index) i: u32) -> @builtin(position) vec4f {
    let c = pass_data[i];
    let t = v / 3u;
    let gone = vec4f(2.0, 2.0, 0.0, 1.0);
    if (t >= c.y) { return gone; }
    let first = (c.x + t) * 3u;
    let m = s.mtx_at + c.z * 3u;
    let p = corner(first + v % 3u, m);
    if (c.w != 0u) {
        let a = corner(first, m);
        let b = corner(first + 1u, m);
        let d = corner(first + 2u, m);
        let far = max(dot(a, a), max(dot(b, b), dot(d, d)));
        let edge = max(dot(a - b, a - b), max(dot(b - d, b - d), dot(d - a, d - a)));
        if (far >= s.reach2 || edge >= 1500.0 * 1500.0) { return gone; }
    }
    let z = clamp(dot(s.z.xyz, p) + s.z.w, 0.0, 1.0);
    return vec4f(dot(s.x.xyz, p) + s.x.w, dot(s.y.xyz, p) + s.y.w, z, 1.0);
}
)";

struct LightUniforms {
    float invProj[16];
    float vp[4];
    float depth[4];
    float amb[4];
    float params[4];
    float rays[4];
    float sky[4];
    float shadow[6][4];
    float shadowInfo[4];
    float shadowBias[4];
    float sunDir[4];
    float sunCol[4];
    float proj[16];
};
static_assert(sizeof(LightUniforms) == 384);

struct ShadowUniforms {
    float rows[3][4];
    float reach2 = 0.f;  // (the stored meshes': clipped triangles, where the matrices start in the pass's data)
    u32 mtxAt = 0;
    u32 pad[2] = {};
};
constexpr u32 kCascades = 2;
constexpr u32 kMaxCasterTris = 400000;

struct RaysUniforms {
    float sun[4];
    float info[4];
};

struct GpuLight {
    float a[4], b[4], col[4];
};
static_assert(sizeof(GpuLight) == 48);

// --- render worker -----------------------------------------------------------------------------------------------------

struct Worker {
    bool init = false;
    wgpu::Sampler samp;
    wgpu::Texture dummy;  // 1 x 1, for a copy that isn't there (normals; rays when off)
    wgpu::TextureView dummyV;
    wgpu::BindGroupLayout lightBgl, raysBgl;
    std::unordered_map<u64, wgpu::RenderPipeline> pipes;  // by target layout and debug (replace) or not (add)
    wgpu::ComputePipeline mask, blur;
    u32 raysW = 0, raysH = 0;
    wgpu::Texture raysA, raysB;  // mask, rays
    wgpu::TextureView raysAV, raysBV;
    bool raysReady = false;
    // the sun's shadow maps: one depth layer per cascade
    wgpu::Texture shadow, shadowDummy;  // (dummy: 1 x 1, read through an always-lit sampler)
    wgpu::TextureView shadowLayer[kCascades], shadowArray, shadowDummyV;
    u32 shadowSize = 0;
    wgpu::Sampler shadowSamp, shadowOff;  // compare less; compare never-fails (no map)
    wgpu::BindGroupLayout shadowBgl;
    wgpu::RenderPipeline shadowPipe;
    wgpu::BindGroupLayout storeBgl;
    wgpu::RenderPipeline storePipe;
    wgpu::Buffer store;  // the stored meshes' triangles (shadowStoreAdd), of this generation
    u32 storeGen = 0;
    wgpu::Buffer casters;  // the triangles, view space (3 floats a corner)
    u64 castersSize = 0;
    // where the next pass's triangles go: each pass of a frame gets its own stretch of the buffer. Queue writes all
    // land before the frame's commands run, so with one shared stretch the top half's maps were drawn with the bottom
    // half's triangles (shadows that changed shape with the view angle). Back to 0 once the frame is submitted
    u64 castersHead = 0;
    bool shadowReady = false;
};
Worker s_w;

// the captured triangles, handed from the game thread to the shadow task (16 slots: two passes a frame, and the render
// worker may be frames behind; a slot overwritten before its task ran left that pass without shadows: flicker)
std::mutex s_casterLock;
std::vector<float> s_casterSlots[16];
u32 s_casterSerial[16] = {};
u32 s_casterNext = 0;

// the stored meshes (lighting.h shadowStoreAdd): the bridge's thread hands out space from the start of the buffer to its
// end, never reusing any; the shadow task writes what is new before it draws
constexpr u32 kStoreTrisMin = 1u << 18, kStoreTrisMax = 1u << 21;  // (9 MB, 75 MB)
struct StoreWrite {
    u32 gen, first;
    std::vector<float> xyz;
};
std::vector<StoreWrite> s_storeWrites;  // (under s_casterLock)
struct Store {
    u32 gen = 1, used = 0, cap = kStoreTrisMin;
    bool full = false;
} s_store;

void workerInit(const wgpu::Device& dev) {
    if (s_w.init) return;
    s_w.init = true;
    const wgpu::SamplerDescriptor sd{.label = "lighting",
                                     .addressModeU = wgpu::AddressMode::ClampToEdge,
                                     .addressModeV = wgpu::AddressMode::ClampToEdge,
                                     .magFilter = wgpu::FilterMode::Linear,
                                     .minFilter = wgpu::FilterMode::Linear};
    s_w.samp = dev.CreateSampler(&sd);
    const wgpu::TextureDescriptor td{.label = "lighting dummy",
                                     .usage = wgpu::TextureUsage::TextureBinding,
                                     .size = {1, 1, 1},
                                     .format = wgpu::TextureFormat::RGBA8Unorm};
    s_w.dummy = dev.CreateTexture(&td);
    s_w.dummyV = s_w.dummy.CreateView();
    {
        const auto tex = [](u32 b, wgpu::TextureSampleType t) {
            return wgpu::BindGroupLayoutEntry{.binding = b,
                                              .visibility = wgpu::ShaderStage::Fragment,
                                              .texture = {.sampleType = t, .viewDimension = wgpu::TextureViewDimension::e2D}};
        };
        const wgpu::BindGroupLayoutEntry e[9] = {
            {.binding = 0,
             .visibility = wgpu::ShaderStage::Fragment,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(LightUniforms)}},
            {.binding = 1,
             .visibility = wgpu::ShaderStage::Fragment,
             .buffer = {.type = wgpu::BufferBindingType::ReadOnlyStorage, .minBindingSize = sizeof(GpuLight)}},
            tex(2, wgpu::TextureSampleType::UnfilterableFloat),
            tex(3, wgpu::TextureSampleType::Float),
            tex(4, wgpu::TextureSampleType::Float),
            tex(5, wgpu::TextureSampleType::Float),
            {.binding = 6, .visibility = wgpu::ShaderStage::Fragment, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
            {.binding = 7,
             .visibility = wgpu::ShaderStage::Fragment,
             .texture = {.sampleType = wgpu::TextureSampleType::Depth, .viewDimension = wgpu::TextureViewDimension::e2DArray}},
            {.binding = 8, .visibility = wgpu::ShaderStage::Fragment, .sampler = {.type = wgpu::SamplerBindingType::Comparison}},
        };
        const wgpu::BindGroupLayoutDescriptor d{.label = "lighting", .entryCount = 9, .entries = e};
        s_w.lightBgl = dev.CreateBindGroupLayout(&d);
    }
    {  // the shadow maps' samplers, the stand-in map, the caster pipeline
        const wgpu::SamplerDescriptor less{.label = "sun shadow",
                                           .addressModeU = wgpu::AddressMode::ClampToEdge,
                                           .addressModeV = wgpu::AddressMode::ClampToEdge,
                                           .magFilter = wgpu::FilterMode::Linear,
                                           .minFilter = wgpu::FilterMode::Linear,
                                           .compare = wgpu::CompareFunction::Less};
        s_w.shadowSamp = dev.CreateSampler(&less);
        const wgpu::SamplerDescriptor off{.label = "sun shadow off", .compare = wgpu::CompareFunction::Always};
        s_w.shadowOff = dev.CreateSampler(&off);
        const wgpu::TextureDescriptor td{.label = "sun shadow dummy",
                                         .usage = wgpu::TextureUsage::TextureBinding,
                                         .size = {1, 1, 1},
                                         .format = wgpu::TextureFormat::Depth32Float};
        s_w.shadowDummy = dev.CreateTexture(&td);
        const wgpu::TextureViewDescriptor vd{.label = "sun shadow dummy",
                                             .dimension = wgpu::TextureViewDimension::e2DArray,
                                             .arrayLayerCount = 1};
        s_w.shadowDummyV = s_w.shadowDummy.CreateView(&vd);
        const wgpu::BindGroupLayoutEntry e{.binding = 0,
                                           .visibility = wgpu::ShaderStage::Vertex,
                                           .buffer = {.type = wgpu::BufferBindingType::Uniform,
                                                      .minBindingSize = sizeof(ShadowUniforms)}};
        const wgpu::BindGroupLayoutDescriptor d{.label = "sun shadow", .entryCount = 1, .entries = &e};
        s_w.shadowBgl = dev.CreateBindGroupLayout(&d);
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kShadowShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "sun shadow"};
        const wgpu::ShaderModule module = dev.CreateShaderModule(&md);
        const wgpu::PipelineLayoutDescriptor pld{.label = "sun shadow", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.shadowBgl};
        const wgpu::VertexAttribute attr{.format = wgpu::VertexFormat::Float32x3, .offset = 0, .shaderLocation = 0};
        const wgpu::VertexBufferLayout vbl{
            .stepMode = wgpu::VertexStepMode::Vertex, .arrayStride = 12, .attributeCount = 1, .attributes = &attr};
        const wgpu::DepthStencilState ds{.format = wgpu::TextureFormat::Depth32Float,
                                         .depthWriteEnabled = true,
                                         .depthCompare = wgpu::CompareFunction::Less,
                                         .depthBiasSlopeScale = 1.5f};
        const wgpu::RenderPipelineDescriptor rd{
            .label = "sun shadow",
            .layout = dev.CreatePipelineLayout(&pld),
            .vertex = {.module = module, .entryPoint = "vs_main", .bufferCount = 1, .buffers = &vbl},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList, .cullMode = wgpu::CullMode::None},
            .depthStencil = &ds,
        };
        s_w.shadowPipe = dev.CreateRenderPipeline(&rd);
        // the stored meshes' pipeline
        const auto storage = [](u32 b) {
            return wgpu::BindGroupLayoutEntry{.binding = b,
                                              .visibility = wgpu::ShaderStage::Vertex,
                                              .buffer = {.type = wgpu::BufferBindingType::ReadOnlyStorage, .minBindingSize = 16}};
        };
        const wgpu::BindGroupLayoutEntry se[3] = {e, storage(1), storage(2)};
        const wgpu::BindGroupLayoutDescriptor sd{.label = "sun shadow meshes", .entryCount = 3, .entries = se};
        s_w.storeBgl = dev.CreateBindGroupLayout(&sd);
        wgpu::ShaderSourceWGSL sw{};
        sw.code = kShadowStoreShader;
        const wgpu::ShaderModuleDescriptor sm{.nextInChain = &sw, .label = "sun shadow meshes"};
        const wgpu::PipelineLayoutDescriptor sl{
            .label = "sun shadow meshes", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.storeBgl};
        wgpu::RenderPipelineDescriptor sr = rd;
        sr.label = "sun shadow meshes";
        sr.layout = dev.CreatePipelineLayout(&sl);
        sr.vertex = {.module = dev.CreateShaderModule(&sm), .entryPoint = "vs_main"};
        s_w.storePipe = dev.CreateRenderPipeline(&sr);
    }
    {
        const wgpu::BindGroupLayoutEntry e[6] = {
            {.binding = 0,
             .visibility = wgpu::ShaderStage::Compute,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(RaysUniforms)}},
            {.binding = 1,
             .visibility = wgpu::ShaderStage::Compute,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 2,
             .visibility = wgpu::ShaderStage::Compute,
             .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 3,
             .visibility = wgpu::ShaderStage::Compute,
             .storageTexture = {.access = wgpu::StorageTextureAccess::WriteOnly,
                                .format = wgpu::TextureFormat::RGBA16Float,
                                .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 4,
             .visibility = wgpu::ShaderStage::Compute,
             .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 5, .visibility = wgpu::ShaderStage::Compute, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
        };
        const wgpu::BindGroupLayoutDescriptor d{.label = "god rays", .entryCount = 6, .entries = e};
        s_w.raysBgl = dev.CreateBindGroupLayout(&d);
        wgpu::ShaderSourceWGSL wgsl{};
        wgsl.code = kRaysShader;
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "god rays"};
        const wgpu::ShaderModule module = dev.CreateShaderModule(&md);
        const wgpu::PipelineLayoutDescriptor pld{.label = "god rays", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.raysBgl};
        const wgpu::PipelineLayout pl = dev.CreatePipelineLayout(&pld);
        const wgpu::ComputePipelineDescriptor m{.label = "god rays mask", .layout = pl, .compute = {.module = module, .entryPoint = "mask"}};
        const wgpu::ComputePipelineDescriptor b{.label = "god rays blur", .layout = pl, .compute = {.module = module, .entryPoint = "blur"}};
        s_w.mask = dev.CreateComputePipeline(&m);
        s_w.blur = dev.CreateComputePipeline(&b);
    }
}

void raysTargets(const wgpu::Device& dev, u32 w, u32 h) {
    w = std::max(1u, w / 4), h = std::max(1u, h / 4);
    if (s_w.raysW == w && s_w.raysH == h && s_w.raysA) return;
    s_w.raysW = w, s_w.raysH = h;
    const auto make = [&](const char* label) {
        const wgpu::TextureDescriptor d{.label = label,
                                        .usage = wgpu::TextureUsage::StorageBinding | wgpu::TextureUsage::TextureBinding,
                                        .size = {w, h, 1},
                                        .format = wgpu::TextureFormat::RGBA16Float};
        return dev.CreateTexture(&d);
    };
    s_w.raysA = make("god rays mask");
    s_w.raysAV = s_w.raysA.CreateView();
    s_w.raysB = make("god rays");
    s_w.raysBV = s_w.raysB.CreateView();
}

struct RaysPayload {
    WGPUTextureView depth, color;  // references held for the task
    aurora::gfx::Range uniforms;
    u32 width, height;  // the copies' size
};

void raysTask(const aurora::gfx::EncoderTaskContext& ctx, const wgpu::CommandEncoder& cmd, const void* payload, size_t size,
              void*) {
    s_w.raysReady = false;
    if (size != sizeof(RaysPayload)) return;
    RaysPayload p;
    memcpy(&p, payload, sizeof p);
    const wgpu::TextureView depth = wgpu::TextureView::Acquire(p.depth);
    const wgpu::TextureView color = wgpu::TextureView::Acquire(p.color);
    if (!depth || !color) return;
    workerInit(ctx.device);
    raysTargets(ctx.device, p.width, p.height);
    const auto group = [&](const wgpu::TextureView& dst, const wgpu::TextureView& src) {
        const wgpu::BindGroupEntry e[6] = {
            {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(RaysUniforms)},
            {.binding = 1, .textureView = depth},
            {.binding = 2, .textureView = color},
            {.binding = 3, .textureView = dst},
            {.binding = 4, .textureView = src},
            {.binding = 5, .sampler = s_w.samp},
        };
        const wgpu::BindGroupDescriptor d{.label = "god rays", .layout = s_w.raysBgl, .entryCount = 6, .entries = e};
        return ctx.device.CreateBindGroup(&d);
    };
    const wgpu::ComputePassDescriptor cpd{.label = "god rays"};
    wgpu::ComputePassEncoder pass = cmd.BeginComputePass(&cpd);
    const u32 gx = (s_w.raysW + 7) / 8, gy = (s_w.raysH + 7) / 8;
    pass.SetPipeline(s_w.mask);
    pass.SetBindGroup(0, group(s_w.raysAV, s_w.raysBV));
    pass.DispatchWorkgroups(gx, gy, 1);
    pass.SetPipeline(s_w.blur);
    pass.SetBindGroup(0, group(s_w.raysBV, s_w.raysAV));
    pass.DispatchWorkgroups(gx, gy, 1);
    pass.End();
    s_w.raysReady = true;
}

void shadowTargets(const wgpu::Device& dev, u32 size) {
    if (s_w.shadow && s_w.shadowSize == size) return;
    s_w.shadowSize = size;
    const wgpu::TextureDescriptor d{.label = "sun shadow",
                                    .usage = wgpu::TextureUsage::RenderAttachment | wgpu::TextureUsage::TextureBinding,
                                    .size = {size, size, kCascades},
                                    .format = wgpu::TextureFormat::Depth32Float};
    s_w.shadow = dev.CreateTexture(&d);
    const wgpu::TextureViewDescriptor all{.label = "sun shadow", .dimension = wgpu::TextureViewDimension::e2DArray,
                                          .arrayLayerCount = kCascades};
    s_w.shadowArray = s_w.shadow.CreateView(&all);
    for (u32 c = 0; c < kCascades; c++) {
        const wgpu::TextureViewDescriptor one{.label = "sun shadow cascade",
                                              .dimension = wgpu::TextureViewDimension::e2D,
                                              .baseArrayLayer = c,
                                              .arrayLayerCount = 1};
        s_w.shadowLayer[c] = s_w.shadow.CreateView(&one);
    }
}

struct ShadowPayload {
    u32 slot, serial, count, size;  // the loose casters (slot, serial, triangles), the map's size
    aurora::gfx::Range uniforms[kCascades];
    u32 storeGen, storeTris, chunks;  // the stored meshes: the store's generation and size, chunks drawn
    aurora::gfx::Range pass;          // chunks, then matrices
};

void shadowTask(const aurora::gfx::EncoderTaskContext& ctx, const wgpu::CommandEncoder& cmd, const void* payload,
                size_t size, void*) {
    s_w.shadowReady = false;
    if (size != sizeof(ShadowPayload)) return;
    ShadowPayload p;
    memcpy(&p, payload, sizeof p);
    workerInit(ctx.device);
    shadowTargets(ctx.device, p.size);
    const u64 bytes = u64(p.count) * 36;
    u64 at = 0;
    {
        std::lock_guard lock(s_casterLock);
        for (const StoreWrite& w : s_storeWrites) {
            if (s_w.storeGen > w.gen) continue;
            if (s_w.storeGen < w.gen || !s_w.store) {  // (a new buffer: earlier passes' commands hold the old one)
                const wgpu::BufferDescriptor bd{.label = "sun shadow meshes",
                                                .usage = wgpu::BufferUsage::Storage | wgpu::BufferUsage::CopyDst,
                                                .size = u64(std::max(p.storeTris, w.first + u32(w.xyz.size() / 9))) * 36};
                s_w.store = ctx.device.CreateBuffer(&bd);
                s_w.storeGen = w.gen;
            }
            ctx.queue.WriteBuffer(s_w.store, u64(w.first) * 36, w.xyz.data(), w.xyz.size() * 4);
        }
        s_storeWrites.clear();
        const std::vector<float>& tris = s_casterSlots[p.slot & 15];
        if (s_casterSerial[p.slot & 15] != p.serial || tris.size() * 4 < bytes) return;
        if (bytes) {
            at = s_w.castersHead;
            if (s_w.castersSize < at + bytes) {
                // a new, bigger buffer (the frame's earlier passes keep the old one: their commands hold it)
                at = 0;
                s_w.castersSize = std::max<u64>(2 * (s_w.castersSize + bytes), 1u << 20);
                const wgpu::BufferDescriptor bd{.label = "sun shadow casters",
                                                .usage = wgpu::BufferUsage::Vertex | wgpu::BufferUsage::CopyDst,
                                                .size = s_w.castersSize};
                s_w.casters = ctx.device.CreateBuffer(&bd);
            }
            ctx.queue.WriteBuffer(s_w.casters, at, tris.data(), bytes);
            s_w.castersHead = at + bytes;
        }
    }
    for (u32 c = 0; c < kCascades; c++) {
        const wgpu::BindGroupEntry e{.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms[c].offset, .size = sizeof(ShadowUniforms)};
        const wgpu::BindGroupDescriptor bd{.label = "sun shadow", .layout = s_w.shadowBgl, .entryCount = 1, .entries = &e};
        const wgpu::RenderPassDepthStencilAttachment da{.view = s_w.shadowLayer[c],
                                                        .depthLoadOp = wgpu::LoadOp::Clear,
                                                        .depthStoreOp = wgpu::StoreOp::Store,
                                                        .depthClearValue = 1.f};
        const wgpu::RenderPassDescriptor rp{.label = "sun shadow", .colorAttachmentCount = 0, .depthStencilAttachment = &da};
        wgpu::RenderPassEncoder pass = cmd.BeginRenderPass(&rp);
        if (bytes) {
            pass.SetPipeline(s_w.shadowPipe);
            pass.SetBindGroup(0, ctx.device.CreateBindGroup(&bd));
            pass.SetVertexBuffer(0, s_w.casters, at, bytes);
            pass.Draw(p.count * 3);
        }
        if (p.chunks && s_w.store && s_w.storeGen == p.storeGen) {
            const wgpu::BindGroupEntry se[3] = {
                e,
                {.binding = 1, .buffer = s_w.store, .size = wgpu::kWholeSize},
                {.binding = 2, .buffer = ctx.storageBuffer, .offset = p.pass.offset, .size = p.pass.size},
            };
            const wgpu::BindGroupDescriptor sd{.label = "sun shadow meshes", .layout = s_w.storeBgl, .entryCount = 3, .entries = se};
            pass.SetPipeline(s_w.storePipe);
            pass.SetBindGroup(0, ctx.device.CreateBindGroup(&sd));
            pass.Draw(ShadowCasters::kChunkTris * 3, p.chunks);
        }
        pass.End();
    }
    s_w.shadowReady = true;
}

void shadowSubmitted(const aurora::gfx::EncoderTaskCompletionContext&, const void*, size_t, void*) {
    s_w.castersHead = 0;
}

struct LightPayload {
    WGPUTextureView depth, normal, color;  // references held for the draw (normal may be null)
    aurora::gfx::Range uniforms, lights;
    u32 debug;
    u32 rays;     // 1: the rays task ran before this draw
    u32 shadows;  // 1: the shadow task ran before this draw
};

wgpu::RenderPipeline& lightPipeline(const aurora::gfx::DrawContext& ctx, bool replace) {
    const auto& layout = ctx.layout;
    wgpu::RenderPipeline& pipe = s_w.pipes[layout.key * 2 + (replace ? 1 : 0)];
    if (pipe) return pipe;
    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = kLightShader;
    const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "lighting"};
    const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
    const wgpu::PipelineLayoutDescriptor pld{.label = "lighting", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.lightBgl};
    // the picture x the shader's alpha (the shadow) + its colour (the lights, the rays); the debug views replace it.
    // The alpha (the game's destination alpha) and the other targets untouched
    const wgpu::BlendState add{
        .color = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::One, .dstFactor = wgpu::BlendFactor::SrcAlpha},
        .alpha = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::Zero, .dstFactor = wgpu::BlendFactor::One},
    };
    std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
    for (u32 i = 0; i < layout.colorAttachmentCount; i++)
        targets[i] = {.format = layout.colorAttachments[i].format,
                      .writeMask = i == aurora::gfx::SceneColorAttachmentIndex
                                       ? wgpu::ColorWriteMask::Red | wgpu::ColorWriteMask::Green | wgpu::ColorWriteMask::Blue
                                       : wgpu::ColorWriteMask::None};
    if (!replace) targets[aurora::gfx::SceneColorAttachmentIndex].blend = &add;
    const wgpu::FragmentState fs{
        .module = module, .entryPoint = "fs_main", .targetCount = layout.colorAttachmentCount, .targets = targets.data()};
    const wgpu::DepthStencilState ds{
        .format = layout.depthStencilFormat, .depthWriteEnabled = false, .depthCompare = wgpu::CompareFunction::Always};
    const wgpu::RenderPipelineDescriptor rd{
        .label = "lighting",
        .layout = ctx.device.CreatePipelineLayout(&pld),
        .vertex = {.module = module, .entryPoint = "vs_main"},
        .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList},
        .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
        .multisample = {.count = layout.sampleCount},
        .fragment = &fs,
    };
    pipe = ctx.device.CreateRenderPipeline(&rd);
    return pipe;
}

void lightDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
               void*) {
    if (size != sizeof(LightPayload)) return;
    LightPayload p;
    memcpy(&p, payload, sizeof p);
    const wgpu::TextureView depth = wgpu::TextureView::Acquire(p.depth);
    const wgpu::TextureView normal = p.normal ? wgpu::TextureView::Acquire(p.normal) : wgpu::TextureView{};
    const wgpu::TextureView color = wgpu::TextureView::Acquire(p.color);
    const bool rays = p.rays && s_w.raysReady;
    const bool shadows = p.shadows && s_w.shadowReady;
    s_w.raysReady = s_w.shadowReady = false;
    if (!depth || !color || !ctx.layout.colorAttachmentCount) return;
    workerInit(ctx.device);
    const wgpu::BindGroupEntry e[9] = {
        {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(LightUniforms)},
        {.binding = 1, .buffer = ctx.storageBuffer, .offset = p.lights.offset, .size = p.lights.size},
        {.binding = 2, .textureView = depth},
        {.binding = 3, .textureView = normal ? normal : s_w.dummyV},
        {.binding = 4, .textureView = color},
        {.binding = 5, .textureView = rays ? s_w.raysBV : s_w.dummyV},
        {.binding = 6, .sampler = s_w.samp},
        {.binding = 7, .textureView = shadows ? s_w.shadowArray : s_w.shadowDummyV},
        {.binding = 8, .sampler = shadows ? s_w.shadowSamp : s_w.shadowOff},  // (always lit without a map)
    };
    const wgpu::BindGroupDescriptor d{.label = "lighting", .layout = s_w.lightBgl, .entryCount = 9, .entries = e};
    // (the viewport and scissor: the full target; the shader maps pixels into the world's viewport itself)
    const u32 w = ctx.layout.colorAttachments[0].width, h = ctx.layout.colorAttachments[0].height;
    pass.SetPipeline(lightPipeline(ctx, p.debug != 0));
    pass.SetBindGroup(0, ctx.device.CreateBindGroup(&d));
    pass.SetViewport(0.f, 0.f, float(w), float(h), 0.f, 1.f);
    pass.SetScissorRect(0, 0, w, h);
    pass.Draw(3);
}

// --- game thread -------------------------------------------------------------------------------------------------------

aurora::gfx::EncoderTaskId s_raysType = aurora::gfx::InvalidEncoderTask;
aurora::gfx::EncoderTaskId s_shadowType = aurora::gfx::InvalidEncoderTask;
float s_casterReach = 0.f;  // how far from the camera the bridge keeps casters (0: no shadows, nothing to capture)
aurora::gfx::DrawTypeId s_lightType = aurora::gfx::InvalidDrawType;
LightingStats s_stats;

// 4 x 4 inverse (rows); false when singular
bool invert(const float m[16], float out[16]) {
    float inv[16];
    inv[0] = m[5] * m[10] * m[15] - m[5] * m[11] * m[14] - m[9] * m[6] * m[15] + m[9] * m[7] * m[14] + m[13] * m[6] * m[11] - m[13] * m[7] * m[10];
    inv[4] = -m[4] * m[10] * m[15] + m[4] * m[11] * m[14] + m[8] * m[6] * m[15] - m[8] * m[7] * m[14] - m[12] * m[6] * m[11] + m[12] * m[7] * m[10];
    inv[8] = m[4] * m[9] * m[15] - m[4] * m[11] * m[13] - m[8] * m[5] * m[15] + m[8] * m[7] * m[13] + m[12] * m[5] * m[11] - m[12] * m[7] * m[9];
    inv[12] = -m[4] * m[9] * m[14] + m[4] * m[10] * m[13] + m[8] * m[5] * m[14] - m[8] * m[6] * m[13] - m[12] * m[5] * m[10] + m[12] * m[6] * m[9];
    inv[1] = -m[1] * m[10] * m[15] + m[1] * m[11] * m[14] + m[9] * m[2] * m[15] - m[9] * m[3] * m[14] - m[13] * m[2] * m[11] + m[13] * m[3] * m[10];
    inv[5] = m[0] * m[10] * m[15] - m[0] * m[11] * m[14] - m[8] * m[2] * m[15] + m[8] * m[3] * m[14] + m[12] * m[2] * m[11] - m[12] * m[3] * m[10];
    inv[9] = -m[0] * m[9] * m[15] + m[0] * m[11] * m[13] + m[8] * m[1] * m[15] - m[8] * m[3] * m[13] - m[12] * m[1] * m[11] + m[12] * m[3] * m[9];
    inv[13] = m[0] * m[9] * m[14] - m[0] * m[10] * m[13] - m[8] * m[1] * m[14] + m[8] * m[2] * m[13] + m[12] * m[1] * m[10] - m[12] * m[2] * m[9];
    inv[2] = m[1] * m[6] * m[15] - m[1] * m[7] * m[14] - m[5] * m[2] * m[15] + m[5] * m[3] * m[14] + m[13] * m[2] * m[7] - m[13] * m[3] * m[6];
    inv[6] = -m[0] * m[6] * m[15] + m[0] * m[7] * m[14] + m[4] * m[2] * m[15] - m[4] * m[3] * m[14] - m[12] * m[2] * m[7] + m[12] * m[3] * m[6];
    inv[10] = m[0] * m[5] * m[15] - m[0] * m[7] * m[13] - m[4] * m[1] * m[15] + m[4] * m[3] * m[13] + m[12] * m[1] * m[7] - m[12] * m[3] * m[5];
    inv[14] = -m[0] * m[5] * m[14] + m[0] * m[6] * m[13] + m[4] * m[1] * m[14] - m[4] * m[2] * m[13] - m[12] * m[1] * m[6] + m[12] * m[2] * m[5];
    inv[3] = -m[1] * m[6] * m[11] + m[1] * m[7] * m[10] + m[5] * m[2] * m[11] - m[5] * m[3] * m[10] - m[9] * m[2] * m[7] + m[9] * m[3] * m[6];
    inv[7] = m[0] * m[6] * m[11] - m[0] * m[7] * m[10] - m[4] * m[2] * m[11] + m[4] * m[3] * m[10] + m[8] * m[2] * m[7] - m[8] * m[3] * m[6];
    inv[11] = -m[0] * m[5] * m[11] + m[0] * m[7] * m[9] + m[4] * m[1] * m[11] - m[4] * m[3] * m[9] - m[8] * m[1] * m[7] + m[8] * m[3] * m[5];
    inv[15] = m[0] * m[5] * m[10] - m[0] * m[6] * m[9] - m[4] * m[1] * m[10] + m[4] * m[2] * m[9] + m[8] * m[1] * m[6] - m[8] * m[2] * m[5];
    const double det = double(m[0]) * inv[0] + double(m[1]) * inv[4] + double(m[2]) * inv[8] + double(m[3]) * inv[12];
    if (!std::isfinite(det) || std::abs(det) < 1e-30) return false;
    for (int i = 0; i < 16; i++) out[i] = float(inv[i] / det);
    return true;
}

}  // namespace

LightingStats lightingStats() { return s_stats; }

lightbuf::Frame s_lightbuf;
const lightbuf::Frame& lightbuf::last() { return s_lightbuf; }
wgpu::TextureView lightbuf::shadowMaps() { return s_w.shadowArray; }
float shadowCasterReach() { return s_casterReach; }

u32 shadowStoreGeneration() { return s_store.gen; }
u32 shadowStoreAdd(const std::vector<float>& xyz) {
    const u32 tris = u32(xyz.size() / 9);
    if (s_store.full || !tris || tris > s_store.cap - s_store.used) {
        s_store.full = s_store.full || tris;
        return kNoShadowMesh;
    }
    const u32 first = s_store.used;
    s_store.used += tris;
    std::lock_guard lock(s_casterLock);
    s_storeWrites.push_back({s_store.gen, first, xyz});
    return first;
}
void shadowStoreNextPass() {
    if (!s_store.full) return;
    s_store = {s_store.gen + 1, 0, std::min(s_store.cap * 2, kStoreTrisMax), false};
}

namespace {

// The cascades: slices of the view (0 .. split, split .. reach), each in a square map round the slice's bounding
// sphere, the map's axes fixed in the world (f.sunX / sunY) and its centre snapped to whole texels, so the shadows'
// edges keep still while the camera moves. Fills the light pass's rows and biases and the shadow task's rows.
void shadowCascades(const LightingFrame& f, const float P[16], float reach, u32 size, LightUniforms& u,
                    ShadowUniforms su[kCascades]) {
    // (small scenes, e.g. the hangar bay, have a fitted reach of a few dozen units: cascade 0 shrinks with it)
    const float split = std::clamp(reach * 0.13f, std::min(150.f, reach * 0.25f), 600.f);
    const float range[kCascades + 1] = {1.f, split, reach};
    const float* L = f.sunDir;
    for (u32 c = 0; c < kCascades; c++) {
        // the slice's corners (view space): x, y at ndc +-1 for depths d (a point (x, y, -d))
        float corner[8][3];
        int k = 0;
        for (int e = 0; e < 2; e++) {
            const float d = range[c + e];
            const float w = P[15] - P[14] * d;
            for (int sy = -1; sy <= 1; sy += 2)
                for (int sx = -1; sx <= 1; sx += 2, k++) {
                    corner[k][0] = P[0] != 0.f ? (float(sx) * w + P[2] * d - P[3]) / P[0] : 0.f;
                    corner[k][1] = P[5] != 0.f ? (float(sy) * w + P[6] * d - P[7]) / P[5] : 0.f;
                    corner[k][2] = -d;
                }
        }
        float mid[3] = {};
        for (auto& q : corner)
            for (int i = 0; i < 3; i++) mid[i] += q[i] / 8.f;
        float r = 0.f;
        for (auto& q : corner) {
            const float dx = q[0] - mid[0], dy = q[1] - mid[1], dz = q[2] - mid[2];
            r = std::max(r, std::sqrt(dx * dx + dy * dy + dz * dz));
        }
        // (steady while the field of view eases: rounded up in steps of 1/8 of its power of two, 16 at 128 and up)
        const float step = std::exp2(std::floor(std::log2(std::max(r, 1.f))) - 3.f);
        r = std::ceil(r / step) * step;
        const float texel = 2.f * r / float(size);
        // the centre in the world-anchored map axes, snapped, then back relative to the camera
        const float ax = mid[0] * f.sunX[0] + mid[1] * f.sunX[1] + mid[2] * f.sunX[2] + f.camLight[0];
        const float ay = mid[0] * f.sunY[0] + mid[1] * f.sunY[1] + mid[2] * f.sunY[2] + f.camLight[1];
        const float cx = std::floor(ax / texel) * texel - f.camLight[0];
        const float cy = std::floor(ay / texel) * texel - f.camLight[1];
        const float cz = mid[0] * L[0] + mid[1] * L[1] + mid[2] * L[2];
        const float depthHalf = r + 2000.f;  // (casters up to 2000 past the sphere towards the sun before clamping)
        float* rx = u.shadow[c * 3];
        float* ry = u.shadow[c * 3 + 1];
        float* rz = u.shadow[c * 3 + 2];
        for (int i = 0; i < 3; i++) rx[i] = f.sunX[i] / r, ry[i] = f.sunY[i] / r, rz[i] = -L[i] / (2.f * depthHalf);
        rx[3] = -cx / r, ry[3] = -cy / r, rz[3] = 0.5f + cz / (2.f * depthHalf);
        memcpy(su[c].rows[0], rx, 16), memcpy(su[c].rows[1], ry, 16), memcpy(su[c].rows[2], rz, 16);
        u.shadowBias[c] = texel;
        u.shadowBias[2 + c] = 1.5f * texel / (2.f * depthHalf);
    }
    u.shadowInfo[1] = split;
}

}  // namespace

bool lightingDraw(const LightingFrame& f, const float sun[3], const float ambient[3], const ShadowCasters& casters) {
    if (aurora::gfx::is_offscreen()) return false;
    const auto& gx = aurora::gx::g_gxState;
    if (gx.projType != GX_PERSPECTIVE) return false;
    if (s_lightType == aurora::gfx::InvalidDrawType) {
        s_raysType = aurora::gfx::register_encoder_task_type({.label = "god rays", .callback = raysTask});
        s_shadowType = aurora::gfx::register_encoder_task_type(
            {.label = "sun shadow", .callback = shadowTask, .afterSubmit = shadowSubmitted});
        s_lightType = aurora::gfx::register_draw_type({.label = "lighting", .draw = lightDraw});
    }
    // the projection as Aurora's own vertex shaders get it (as terrain_draw.cpp), and its inverse
    auto proj = gx.proj;
    if constexpr (aurora::gx::UseReversedZ) proj.m2 = proj.m2 * aurora::Vec4<float>{-1.f, -1.f, -1.f, -1.f};
    else proj.m2 = proj.m2 + proj.m3;
    aurora::gx::apply_widescreen_scale(proj);
    float P[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) P[r * 4 + c] = proj[r][c];
    LightUniforms u{};
    if (!invert(P, u.invProj)) return false;
    std::memcpy(u.proj, P, sizeof P);
    const auto& rv = gx.renderViewport;
    if (!(rv.width > 1.f) || !(rv.height > 1.f)) return false;
    u.vp[0] = rv.left, u.vp[1] = rv.top, u.vp[2] = rv.width, u.vp[3] = rv.height;
    const auto& vp = gx.logicalViewport;
    u.depth[0] = aurora::gx::UseReversedZ ? 1.f - vp.zfar : vp.znear;
    u.depth[1] = vp.zfar - vp.znear;
    if (std::abs(u.depth[1]) < 1e-6f) return false;
    u.depth[2] = aurora::gx::UseReversedZ ? 1.f : 0.f;
    // the sky: anything past 0.8 of the projection's far distance (the game's sky dome sits near the far end), or
    // within 1e-5 of the cleared depth (skyboxes, gx_bridge.cpp skyCube; nothing drawn)
    {
        const bool rev = aurora::gx::UseReversedZ;
        float sky = rev ? 1e-5f : 1.f - 1e-5f;
        const float z2 = P[10], z3 = P[11], w2 = P[14], w3 = P[15];
        float projFar = 0.f;
        if (z2 != 0.f) projFar = std::max(projFar, z3 / z2);
        if (z2 != w2) projFar = std::max(projFar, (z3 - w3) / (z2 - w2));
        if (projFar > 100.f && projFar < 1e9f) {
            const float d = 0.8f * projFar, w = w3 - w2 * d;  // a point straight ahead at d: (0, 0, -d, 1)
            if (std::abs(w) > 1e-9f) {
                const float stored = u.depth[0] + (z3 - z2 * d) / w * u.depth[1];
                if (std::isfinite(stored)) sky = rev ? std::max(sky, stored) : std::min(sky, stored);
            }
        }
        u.sky[0] = sky;
    }

    // the copies: colour, depth and (the first request turns Aurora's normal target on from the next frame) normals
    aurora::gfx::ResolvedTargets out;
    if (!aurora::gfx::resolve_pass({.color = true, .depth = true, .normal = true}, out) || !out.depth || !out.color) {
        s_stats.depth = false;
        return false;
    }
    s_stats.depth = true;
    s_stats.normals = bool(out.normal);
    u.depth[3] = out.normal ? 1.f : 0.f;

    // the lights: the frame's, the nearest first, at most max_lights
    const u32 maxLights = u32(std::clamp(gfxsettings::maxLights(), 1, int(kMaxLights)));
    std::vector<GpuLight> gl;
    gl.reserve(std::min<size_t>(f.lights.size(), maxLights) + 1);
    std::vector<GpuLight> hulls;  // the small ships whose engines are among them
    u32 bolts = 0, game = 0;
    for (const FrameLight2& l : f.lights) {
        if (gl.size() >= maxLights) break;
        GpuLight g{};
        for (int c = 0; c < 3; c++) g.a[c] = l.a[c], g.b[c] = l.b[c], g.col[c] = l.rgb[c];
        g.a[3] = l.radius;
        g.b[3] = l.line ? 1.f : (l.kind == 4 || l.block) ? 2.f : 0.f;  // (2: kept from shining through a hull)
        if (l.cone > 0.f) {  // a spot: its direction, scaled by 1 + its cone's cos (the shader takes both back)
            for (int c = 0; c < 3; c++) g.b[c] = l.b[c] * (1.f + l.cone);
            g.b[3] = 3.f;
        }
        g.col[3] = l.intensity;
        if (l.kind == 4) {
            g.b[2] = l.own[3] > 0.f ? 1.f : 0.f;
            if (l.own[3] > 0.f && std::none_of(hulls.begin(), hulls.end(), [&](const GpuLight& h) { return std::equal(l.own, l.own + 4, h.a); })) {
                GpuLight h{};
                std::copy(l.own, l.own + 4, h.a);
                hulls.push_back(h);
            }
        }
        gl.push_back(g);
        (l.line ? bolts : game)++;
    }
    const u32 count = u32(gl.size());
    gl.insert(gl.end(), hulls.begin(), hulls.end());
    u.sky[1] = float(hulls.size());
    if (gl.empty()) gl.push_back(GpuLight{});  // (the binding can't be empty)
    s_stats.lights = count, s_stats.bolts = bolts, s_stats.gameLights = game;
    s_stats.gameShown = 0;
    for (const FrameLight2& l : f.lights) {
        if (l.line || l.kind != 3) continue;
        LightingStats::Game g{{l.a[0], l.a[1], l.a[2]}, l.radius, {l.rgb[0], l.rgb[1], l.rgb[2]}, l.intensity};
        u32 i = s_stats.gameShown < 3 ? s_stats.gameShown++ : 3;
        if (i == 3) {  // (keep the 3 biggest)
            i = 0;
            for (u32 k = 1; k < 3; k++)
                if (s_stats.game[k].radius < s_stats.game[i].radius) i = k;
            if (s_stats.game[i].radius >= g.radius) continue;
        }
        s_stats.game[i] = g;
    }
    for (int c = 0; c < 3; c++) u.amb[c] = ambient[c];
    u.amb[3] = float(count);
    const int debug = std::clamp(gfxsettings::lightingDebug(), 0, 4);
    u.params[0] = float(gfxsettings::lightStrength());
    u.params[1] = float(debug);
    u.params[2] = 0.08f;  // (a black hull still catches a little of a passing bolt)
    u.params[3] = 3.f;

    // god rays: the sun's spot on the screen (a direction: w 0), only while it is in front and not far off the edge
    bool rays = false;
    RaysUniforms ru{};
    if (gfxsettings::godRays() && f.hasSun && debug == 0) {
        float clip[4];
        for (int r = 0; r < 4; r++) clip[r] = P[r * 4] * f.sunDir[0] + P[r * 4 + 1] * f.sunDir[1] + P[r * 4 + 2] * f.sunDir[2];
        if (clip[3] > 1e-4f) {
            const float nx = clip[0] / clip[3], ny = clip[1] / clip[3];
            const float off = std::max(std::abs(nx), std::abs(ny));  // 1 = the screen's edge
            const float edge = std::clamp(1.f - (off - 1.f) / 0.6f, 0.f, 1.f);  // gone 0.6 screens past the edge
            const float facing = std::clamp(-f.sunDir[2], 0.f, 1.f);             // the sun ahead (view looks down -z)
            const float vis = edge * facing;
            const float strength = float(gfxsettings::godRaysStrength());
            if (vis > 0.01f && strength > 0.f && out.width && out.height) {
                const float px = rv.left + (nx * 0.5f + 0.5f) * rv.width, py = rv.top + (0.5f - ny * 0.5f) * rv.height;
                ru.sun[0] = px / float(out.width), ru.sun[1] = py / float(out.height);
                ru.sun[2] = 0.85f;  // a ray reaches 85% of the way to the sun
                ru.sun[3] = 0.965f;
                ru.info[0] = u.depth[2];
                ru.info[1] = 6.f;  // the mask fades to 1/e at ~0.4 of the screen from the sun
                ru.info[2] = float(out.width) / float(out.height);
                ru.info[3] = u.sky[0];
                const float k = vis * strength * 0.65f;
                for (int c = 0; c < 3; c++) u.rays[c] = std::min(1.5f, sun[c]) * k;
                u.rays[3] = 1.f;
                rays = true;
            }
        }
    }
    s_stats.rays = rays;

    if (rays) {
        RaysPayload rp{out.depth.Get(), out.color.Get(), {}, out.width, out.height};
        rp.uniforms = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&ru), sizeof ru);
        if (rp.uniforms.size) {
            wgpuTextureViewAddRef(rp.depth);
            wgpuTextureViewAddRef(rp.color);
            if (!aurora::gfx::push_encoder_task(s_raysType, &rp, sizeof rp)) {
                wgpuTextureViewRelease(rp.depth);
                wgpuTextureViewRelease(rp.color);
                rays = false, u.rays[3] = 0.f;
            }
        } else {
            rays = false, u.rays[3] = 0.f;
        }
    }
    // the sun's shadows: the models of this pass (the bridge's capture, view space) into the cascades' maps
    bool shadows = false;
    // the cascades only cover as far as there is something to cast a shadow (and a little past it, for the ground
    // under it): at the full shadow_distance (3000) a ship 10 units long in the hangar bay got a map texel of a fifth
    // of a unit, and saw-tooth shadow edges (2026-12-11, Ship Editor). Rounded up to a power of two so the maps
    // keep still while the camera moves.
    const float fullReach = float(gfxsettings::shadowDistance());
    float reach = fullReach;
    {
        const float far = casters.depth;
        if (far > 0.f) reach = std::min(fullReach, std::exp2(std::ceil(std::log2(far * 1.5f + 32.f))));
    }
    s_casterReach = gfxsettings::shadows() ? fullReach + 1500.f : 0.f;
    for (int c = 0; c < 3; c++) u.sunDir[c] = f.sunDir[c], u.sunCol[c] = sun[c];
    if (gfxsettings::shadows() && f.hasSun && f.sunDir[0] * f.sunDir[0] + f.sunDir[1] * f.sunDir[1] + f.sunDir[2] * f.sunDir[2] > 0.5f) {
        const u32 size = u32(gfxsettings::shadowSize());
        ShadowUniforms su[kCascades]{};
        shadowCascades(f, P, reach, size, u, su);
        const std::vector<float>& loose = casters.loose;
        const u32 tris = u32(std::min<size_t>(loose.size() / 9, kMaxCasterTris));
        ShadowPayload sp{0, 0, tris, size, {}, s_store.gen, s_store.cap, 0, {}};
        bool ok = true;
        if (!casters.chunks.empty()) {
            static std::vector<u8> data;  // (chunks, then matrices)
            const size_t a = casters.chunks.size() * sizeof(ShadowCasters::Chunk), b = casters.mtx.size() * 4;
            data.resize(a + b);
            memcpy(data.data(), casters.chunks.data(), a), memcpy(data.data() + a, casters.mtx.data(), b);
            sp.pass = aurora::gfx::push_storage(data.data(), data.size());
            if (sp.pass.size) sp.chunks = u32(casters.chunks.size());
            for (ShadowUniforms& s : su) s.reach2 = s_casterReach * s_casterReach, s.mtxAt = u32(casters.chunks.size());
        }
        for (u32 c = 0; c < kCascades && ok; c++) {
            sp.uniforms[c] = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&su[c]), sizeof su[c]);
            ok = sp.uniforms[c].size != 0;
        }
        if (ok) {
            {
                std::lock_guard lock(s_casterLock);
                sp.slot = s_casterNext++ & 15;
                s_casterSlots[sp.slot].assign(loose.begin(), loose.begin() + size_t(tris) * 9);
                sp.serial = ++s_casterSerial[sp.slot];
            }
            shadows = aurora::gfx::push_encoder_task(s_shadowType, &sp, sizeof sp);
        }
        s_stats.casters = tris;
        for (const ShadowCasters::Chunk& c : casters.chunks) s_stats.casters += c.count;
    } else {
        s_stats.casters = 0;
    }
    if (shadows) {
        u.shadowInfo[0] = 1.f;
        u.shadowInfo[2] = reach;
        u.shadowInfo[3] = float(gfxsettings::shadowStrength());
    }
    s_stats.shadows = shadows;
    {  // handed on to the fog engine (lightbuf.h)
        auto& lb = s_lightbuf;
        lb.pass++;
        lb.lights.assign(reinterpret_cast<const lightbuf::Light*>(gl.data()),
                         reinterpret_cast<const lightbuf::Light*>(gl.data()) + count);
        std::memcpy(lb.view, f.view, sizeof lb.view);
        for (int c = 0; c < 3; c++) lb.sunDir[c] = f.sunDir[c], lb.sunCol[c] = sun[c], lb.ambient[c] = ambient[c];
        lb.hasSun = f.hasSun;
        lb.shadows = shadows;
        if (shadows) std::memcpy(lb.cascade, u.shadow, sizeof lb.cascade);
        lb.split = u.shadowInfo[1];
        lb.reach = shadows ? reach : 0.f;
    }
    if (count == 0 && !rays && !shadows && debug == 0) return true;  // (nothing to add this pass; the copies are made)

    LightPayload lp{out.depth.Get(), out.normal ? out.normal.Get() : nullptr, out.color.Get(), {}, {}, u32(debug),
                    rays ? 1u : 0u, shadows ? 1u : 0u};
    lp.uniforms = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&u), sizeof u);
    lp.lights = aurora::gfx::push_storage(reinterpret_cast<const uint8_t*>(gl.data()), gl.size() * sizeof(GpuLight));
    if (!lp.uniforms.size || !lp.lights.size) return false;
    wgpuTextureViewAddRef(lp.depth);
    if (lp.normal) wgpuTextureViewAddRef(lp.normal);
    wgpuTextureViewAddRef(lp.color);
    if (!aurora::gfx::push_custom_draw(s_lightType, &lp, sizeof lp)) {
        wgpuTextureViewRelease(lp.depth);
        if (lp.normal) wgpuTextureViewRelease(lp.normal);
        wgpuTextureViewRelease(lp.color);
        return false;
    }
    return true;
}

}  // namespace rt::gfx
