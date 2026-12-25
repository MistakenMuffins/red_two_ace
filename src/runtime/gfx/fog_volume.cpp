// Volumetric fog (fog_volume.h): the settings, level.json and Lua side (rt::fogvol, game thread) and the GPU side
// (rt::gfx::fogVolumeDraw on the game thread, its encoder task and custom draw on Aurora's render worker).
//
// Positions come back as the lighting engine's do (gfx/lighting_draw.cpp): a pixel's place in the world's viewport
// (Aurora's render viewport) and its depth (undoing the viewport's depth range) through the inverse of the projection
// as Aurora's shaders get it (reversed Z, widescreen). The grid's cells use the same inverse for their rays, so the
// grid, the depth and the lighting engine's lights and shadow maps (view space, gfx/lightbuf.h) all line up.
#include "fog_volume.h"

#include "gx_bridge.h"
#include "lightbuf.h"
#include "mat4.h"
#include "../ext.h"
#include "../environment.h"
#include "../gfx_settings.h"
#include "../lua_core.h"
#include "../runtime.h"
#include "../terrain.h"
#include "../weather.h"

#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>

#include "../../../extern/aurora/lib/gx/fifo.hpp"
#include "../../../extern/aurora/lib/gx/gx.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <tuple>
#include <unordered_map>

// ---- settings, level.json, fades (game thread) ----------------------------------------------------------------------
namespace rt::fogvol {
namespace {

using Clock = std::chrono::steady_clock;

Volume s_from, s_to;
Clock::time_point s_fadeStart{};
double s_fadeSeconds = 0;
bool s_level = false;   // a custom level is running (levelStart .. levelEnd)
u64 s_drawFrame = 0;    // gfx::frames() when the volume last drew (takesOver)
u64 s_cloudFrame = 0;   // ... and when it last drew the cloud layer (cloudsTakeOver)
bool s_drewClouds = false;
bool s_drewOnce = false;
std::vector<CloudFlash> s_cloudFlashes;  // (setCloudFlashes, game thread)

double fadeDone() {
    if (s_fadeSeconds <= 0) return 1.0;
    const double t = std::chrono::duration<double>(Clock::now() - s_fadeStart).count() / s_fadeSeconds;
    return std::clamp(t, 0.0, 1.0);
}

Volume lerp(const Volume& a, const Volume& b, double t) {
    if (t >= 1.0) return b;
    Volume v = b;
    const auto m = [t](double x, double y) { return x + (y - x) * t; };
    // turning on or off fades the density from / to nothing
    const double da = a.on ? a.density : 0.0, db = b.on ? b.density : 0.0;
    v.on = a.on || b.on;
    v.density = m(da, db);
    v.floor = m(a.floor, b.floor);
    v.falloff = m(a.falloff, b.falloff);
    v.noise = m(a.noise, b.noise);
    v.noiseSize = m(a.noiseSize, b.noiseSize);
    v.glow = m(a.glow, b.glow);
    v.shafts = m(a.shafts, b.shafts);
    v.sky = m(a.sky, b.sky);
    v.lights = m(a.lights, b.lights);
    v.halo = m(a.halo, b.halo);
    v.haloWidth = m(a.haloWidth, b.haloWidth);
    v.boltReach = m(a.boltReach, b.boltReach);
    v.pointReach = m(a.pointReach, b.pointReach);
    v.clear = m(a.clear, b.clear);
    v.engineGlow = m(a.engineGlow, b.engineGlow);
    v.engineWidth = m(a.engineWidth, b.engineWidth);
    v.cloudDensity = m(a.cloudDensity, b.cloudDensity);
    v.cloudDetail = m(a.cloudDetail, b.cloudDetail);
    v.cloudMotion = m(a.cloudMotion, b.cloudMotion);
    v.windX = m(a.windX, b.windX);
    v.windZ = m(a.windZ, b.windZ);
    return v;
}

Volume clampVolume(Volume v) {
    v.density = std::clamp(v.density, 0.0, 8.0);
    v.falloff = std::clamp(v.falloff, 0.0, 100000.0);
    v.noise = std::clamp(v.noise, 0.0, 1.0);
    v.noiseSize = std::clamp(v.noiseSize, 50.0, 20000.0);
    v.glow = std::clamp(v.glow, 0.0, 0.9);
    v.shafts = std::clamp(v.shafts, 0.0, 1.0);
    v.sky = std::clamp(v.sky, 0.0, 1.0);
    v.lights = std::clamp(v.lights, 0.0, 4.0);
    v.halo = std::clamp(v.halo, 0.0, 4.0);
    v.haloWidth = std::clamp(v.haloWidth, 0.5, 30.0);
    v.boltReach = std::clamp(v.boltReach, 0.0, 400.0);
    v.pointReach = std::clamp(v.pointReach, 0.0, 400.0);
    v.clear = std::clamp(v.clear, 0.0, 2000.0);
    v.engineGlow = std::clamp(v.engineGlow, 0.0, 4.0);
    v.engineWidth = std::clamp(v.engineWidth, 1.0, 400.0);
    v.cloudDensity = std::clamp(v.cloudDensity, 0.0, 8.0);
    v.cloudDetail = std::clamp(v.cloudDetail, 0.0, 4.0);
    v.cloudMotion = std::clamp(v.cloudMotion, 0.0, 8.0);
    v.windX = std::clamp(v.windX, -2000.0, 2000.0);
    v.windZ = std::clamp(v.windZ, -2000.0, 2000.0);
    if (!std::isfinite(v.floor)) v.floor = 0;
    v.floor = std::clamp(v.floor, -100000.0, 100000.0);
    return v;
}

bool same(const Volume& a, const Volume& b) {
    const auto eq = [](double x, double y) { return std::fabs(x - y) < 1e-4; };
    return a.on == b.on && eq(a.density, b.density) && eq(a.floor, b.floor) && eq(a.falloff, b.falloff) &&
           eq(a.noise, b.noise) && eq(a.noiseSize, b.noiseSize) && eq(a.glow, b.glow) && eq(a.shafts, b.shafts) &&
           eq(a.sky, b.sky) && eq(a.lights, b.lights) && eq(a.halo, b.halo) && eq(a.haloWidth, b.haloWidth) && eq(a.boltReach, b.boltReach) && eq(a.pointReach, b.pointReach) && eq(a.clear, b.clear) && eq(a.engineGlow, b.engineGlow) && eq(a.engineWidth, b.engineWidth) &&
           a.clouds == b.clouds && eq(a.cloudDensity, b.cloudDensity) && eq(a.cloudDetail, b.cloudDetail) && eq(a.cloudMotion, b.cloudMotion) &&
           eq(a.windX, b.windX) && eq(a.windZ, b.windZ);
}

std::string fromJson(const nlohmann::json& j, Volume& v) {
    if (!j.is_object()) return "\"volume\" must be an object";
    const auto num = [&](const char* key, double& out) {
        if (const auto it = j.find(key); it != j.end() && it->is_number()) out = it->get<double>();
    };
    if (const auto it = j.find("on"); it != j.end() && it->is_boolean()) v.on = it->get<bool>();
    num("density", v.density);
    num("floor", v.floor);
    num("falloff", v.falloff);
    num("noise", v.noise);
    num("noise_size", v.noiseSize);
    num("glow", v.glow);
    num("shafts", v.shafts);
    num("sky", v.sky);
    num("lights", v.lights);
    num("halo", v.halo);
    num("halo_width", v.haloWidth);
    num("bolt_reach", v.boltReach);
    num("point_reach", v.pointReach);
    num("clear", v.clear);
    num("engine_glow", v.engineGlow);
    num("engine_width", v.engineWidth);
    if (const auto it = j.find("clouds"); it != j.end() && it->is_boolean()) v.clouds = it->get<bool>();
    num("cloud_density", v.cloudDensity);
    num("cloud_detail", v.cloudDetail);
    num("cloud_motion", v.cloudMotion);
    if (const auto it = j.find("wind"); it != j.end() && it->is_object()) {
        if (const auto x = it->find("x"); x != it->end() && x->is_number()) v.windX = x->get<double>();
        if (const auto z = it->find("z"); z != it->end() && z->is_number()) v.windZ = z->get<double>();
    }
    v = clampVolume(v);
    return "";
}

double round2(double x) { return std::round(x * 100.0) / 100.0; }

}  // namespace

void levelStart(const nlohmann::json& env) {
    Volume v;
    if (env.is_object() && env.contains("volume")) {
        const std::string why = fromJson(env["volume"], v);
        if (!why.empty()) logf("fog", "level.json env.volume: %s (the defaults)", why.c_str()), v = Volume{};
    }
    s_from = s_to = v;
    s_fadeSeconds = 0;
    s_level = true;
    s_drawFrame = 0, s_drewOnce = false;
    s_cloudFrame = 0, s_drewClouds = false;
}

void levelEnd() {
    s_level = false;
    s_from = s_to = Volume{};
    s_fadeSeconds = 0;
}

Volume volume() { return s_to; }
Volume shown() { return lerp(s_from, s_to, fadeDone()); }

std::string setVolume(const Volume& v, double seconds) {
    if (!s_level) return "no custom level is running";
    if (v.on != s_to.on) logf("fog", "volumetric fog %s (env.set_volume)", v.on ? "on" : "off");
    s_from = shown();
    s_to = clampVolume(v);
    s_fadeStart = Clock::now();
    s_fadeSeconds = std::max(0.0, seconds);
    return "";
}

bool changed() { return !same(s_to, Volume{}); }

void toJson(nlohmann::ordered_json& env) {
    if (!changed()) return;
    const Volume& v = s_to;
    nlohmann::ordered_json j = nlohmann::ordered_json::object();
    j["on"] = v.on;
    j["density"] = round2(v.density);
    j["floor"] = std::round(v.floor);
    j["falloff"] = std::round(v.falloff);
    j["noise"] = round2(v.noise);
    j["noise_size"] = std::round(v.noiseSize);
    j["glow"] = round2(v.glow);
    j["shafts"] = round2(v.shafts);
    j["sky"] = round2(v.sky);
    j["lights"] = round2(v.lights);
    j["halo"] = round2(v.halo);
    j["halo_width"] = round2(v.haloWidth);
    j["bolt_reach"] = round2(v.boltReach);
    j["point_reach"] = round2(v.pointReach);
    j["clear"] = round2(v.clear);
    j["engine_glow"] = round2(v.engineGlow);
    j["engine_width"] = round2(v.engineWidth);
    j["clouds"] = v.clouds;
    j["cloud_density"] = round2(v.cloudDensity);
    j["cloud_detail"] = round2(v.cloudDetail);
    j["cloud_motion"] = round2(v.cloudMotion);
    j["wind"] = {{"x", std::round(v.windX)}, {"z", std::round(v.windZ)}};
    env["volume"] = j;
}

bool takesOver() {
    if (kParked) return false;
    if (!s_level || !s_drewOnce || gfxsettings::fogQuality() < 2 || !gfxsettings::lighting()) return false;
    if (!shown().on) return false;
    return s_drawFrame + 3 >= gfx::frames();
}

bool cloudsTakeOver() {
    if (!takesOver() || !s_drewClouds || !shown().clouds || !gfxsettings::volumeClouds()) return false;
    return s_cloudFrame + 3 >= gfx::frames();
}

// (fog_volume.cpp's GPU side)
void noteDrawn() {
    s_drawFrame = gfx::frames();
    s_drewOnce = true;
}
void noteCloudsDrawn() {
    s_cloudFrame = gfx::frames();
    s_drewClouds = true;
}
bool levelRunning() { return s_level; }
void setCloudFlashes(std::vector<CloudFlash>&& flashes) { s_cloudFlashes = std::move(flashes); }
const std::vector<CloudFlash>& cloudFlashes() { return s_cloudFlashes; }

}  // namespace rt::fogvol

// ---- the GPU side ---------------------------------------------------------------------------------------------------
namespace rt::gfx {
namespace {

// the shared part of the three shaders: the uniforms, rays, slices
const char* kCommon = R"(
struct U {
    inv_proj: mat4x4f,   // clip -> view (rows; v * m)
    proj: mat4x4f,       // view -> clip
    prev_proj: mat4x4f,  // the last frame's (this slot's) view -> clip
    vp: vec4f,           // the world's viewport in target pixels: x y w h
    depth: vec4f,        // x y: stored depth = x + (z / w) y; z: 1 = reversed Z; w: the stored depth past which a pixel is sky
    grid: vec4f,         // cells across, down, deep; the frame number
    slices: vec4f,       // x: the nearest slice's distance, y: ln(far / near), z: this frame's jitter (0..1), w: far
    fog_col: vec4f,      // rgb: the fog's colour, w: its density (extinction per unit)
    height: vec4f,       // x: the fog floor (world y), y: 1 / falloff (0 = none), z: the camera's unlit zone (lights), w: noise amount
    noise: vec4f,        // x: 1 / noise size, y z: the wind's drift (noise space), w: the history's weight (0 = none)
    sun_dir: vec4f,      // xyz: towards the sun (view space), w: 1 = there is a sun
    sun_col: vec4f,      // rgb: the sun's colour, w: the phase's g (glow)
    amb: vec4f,          // rgb: ambient, w: the number of lights
    params: vec4f,       // x: the sun's share (shafts), y: the lights' strength, z: the sky's share, w: debug view
    inv_view: array<vec4f, 3>,   // view -> world, 3 rows
    prev_view: array<vec4f, 3>,  // the last frame's world -> view, 3 rows
    shadow: array<vec4f, 6>,     // per cascade 3 rows from view space: the map's x, y (-1..1) and depth
    shadow_info: vec4f,          // x: 1 = shadows, y: cascade 0's far end, z: their reach, w: 1 = the history is good
    bolt: vec4f,                 // x: a bolt's halo strength, y: its width, z: the fog lit round a bolt's path, w: round a point
    bolt2: vec4f,                // x: a point light's (engine's) glow strength, y: its width
    cloud0: vec4f,               // the cloud layer: x base, y top (world heights), z cover (0 - 1), w the shapes' change (motion)
    cloud1: vec4f,               // x: 1 / shape size, y z: the wind's drift (world units), w: detail (0 - 4)
    cloud2: vec4f,               // rgb: the clouds' colour, w: extinction per unit at full density
    cloud3: vec4f,               // x y: the cloud picture's size, z: the farthest cloud, w: march steps (0 = no clouds)
    cflash: array<vec4f, 16>,    // flashes in the clouds (big_bolt.cpp), 2 each: xyz world position, w reach; rgb colour, w brightness
    cflash_n: vec4f,             // x: how many
};
@group(0) @binding(0) var<uniform> u: U;

// a view-space ray (z = -1) through a point of the viewport (0..1, y down)
fn view_ray(uv: vec2f) -> vec3f {
    let ndc = vec2f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0);
    let v = vec4f(ndc, 0.5, 1.0) * u.inv_proj;
    let p = v.xyz / v.w;
    return p / max(-p.z, 1e-6);
}
// the distance (along -z) of a slice edge z (0..cells deep)
fn slice_dist(z: f32) -> f32 {
    return u.slices.x * exp(z / u.grid.z * u.slices.y);
}
// where a distance falls in the slices (0..1)
fn slice_of(d: f32) -> f32 {
    return clamp(log(max(d, u.slices.x) / u.slices.x) / u.slices.y, 0.0, 1.0);
}
fn to_world(p: vec3f) -> vec3f {
    return vec3f(dot(u.inv_view[0].xyz, p) + u.inv_view[0].w, dot(u.inv_view[1].xyz, p) + u.inv_view[1].w,
                 dot(u.inv_view[2].xyz, p) + u.inv_view[2].w);
}
)";

// inject: per cell, the fog's density and the light it scatters (rgb light, a extinction), blended with the last frame
const char* kInject = R"(
struct Light {
    a: vec4f,    // xyz the point (a line's one end), w the radius
    b: vec4f,    // xyz a line's other end, w: 1 = a line
    col: vec4f,  // rgb, w intensity
};
@group(0) @binding(1) var<storage, read> lights: array<Light>;
@group(0) @binding(2) var shadow_tex: texture_depth_2d_array;
@group(0) @binding(3) var shadow_samp: sampler_comparison;
@group(0) @binding(4) var history: texture_3d<f32>;
@group(0) @binding(5) var lin: sampler;
@group(0) @binding(6) var out_tex: texture_storage_3d<rgba16float, write>;  // the history: fog colour x sun, density
@group(0) @binding(7) var lit_tex: texture_storage_3d<rgba16float, write>;  // + the glow and the lights: integrated

fn hash3(p: vec3f) -> f32 {
    var q = fract(p * 0.1031);
    q = q + dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
fn vnoise(p: vec3f) -> f32 {
    let i = floor(p);
    let f = fract(p);
    let s = f * f * (3.0 - 2.0 * f);
    let n000 = hash3(i);
    let n100 = hash3(i + vec3f(1.0, 0.0, 0.0));
    let n010 = hash3(i + vec3f(0.0, 1.0, 0.0));
    let n110 = hash3(i + vec3f(1.0, 1.0, 0.0));
    let n001 = hash3(i + vec3f(0.0, 0.0, 1.0));
    let n101 = hash3(i + vec3f(1.0, 0.0, 1.0));
    let n011 = hash3(i + vec3f(0.0, 1.0, 1.0));
    let n111 = hash3(i + vec3f(1.0, 1.0, 1.0));
    let x00 = mix(n000, n100, s.x);
    let x10 = mix(n010, n110, s.x);
    let x01 = mix(n001, n101, s.x);
    let x11 = mix(n011, n111, s.x);
    return mix(mix(x00, x10, s.y), mix(x01, x11, s.y), s.z);
}
fn fbm(p: vec3f) -> f32 {
    return vnoise(p) * 0.55 + vnoise(p * 2.07 + vec3f(17.0, 3.0, 9.0)) * 0.3 + vnoise(p * 4.13 + vec3f(5.0, 11.0, 23.0)) * 0.15;
}

fn density(w: vec3f) -> f32 {
    var d = u.fog_col.w;  // (from the camera out: real fog has no clear ring round you, so the level fog's start is not used)
    if (u.height.y > 0.0) {
        d = d * exp(-max(w.y - u.height.x, 0.0) * u.height.y);
    }
    if (u.height.w > 0.0) {
        let n = fbm(w * u.noise.x + vec3f(u.noise.y, 0.0, u.noise.z));
        d = d * clamp(1.0 + (n - 0.5) * 4.0 * u.height.w, 0.0, 3.0);
    }
    return d;
}

// how much of the sun reaches a point (the lighting engine's cascades; 1 past their reach)
fn sun_vis(pos: vec3f) -> f32 {
    if (u.shadow_info.x < 0.5) { return 1.0; }
    let dist = -pos.z;
    if (dist < 0.0 || dist > u.shadow_info.z) { return 1.0; }
    var c = 0u;
    if (dist > u.shadow_info.y) { c = 1u; }
    let rx = u.shadow[c * 3u];
    let ry = u.shadow[c * 3u + 1u];
    let rz = u.shadow[c * 3u + 2u];
    let sx = dot(rx.xyz, pos) + rx.w;
    let sy = dot(ry.xyz, pos) + ry.w;
    let sz = dot(rz.xyz, pos) + rz.w;
    if (abs(sx) > 0.999 || abs(sy) > 0.999 || sz > 1.0 || sz < 0.0) { return 1.0; }
    let uv = vec2f(sx * 0.5 + 0.5, 0.5 - sy * 0.5);
    let s = textureSampleCompareLevel(shadow_tex, shadow_samp, uv, c, sz - 0.0005);
    return mix(s, 1.0, smoothstep(0.8, 1.0, dist / u.shadow_info.z));
}

fn hg(c: f32, g: f32) -> f32 {
    return (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5);
}

@compute @workgroup_size(4, 4, 4)
fn main(@builtin(global_invocation_id) id: vec3u) {
    let dims = vec3u(u.grid.xyz);
    if (id.x >= dims.x || id.y >= dims.y || id.z >= dims.z) { return; }
    let uv = (vec2f(id.xy) + 0.5) / u.grid.xy;
    let ray = view_ray(uv);
    let dist = slice_dist(f32(id.z) + u.slices.z);
    let pos = ray * dist;
    let w = to_world(pos);
    let sigma = density(w);

    // the fog's own light: its colour, the sun's share darkened in shadow, and a soft glow of the sun's colour round
    // the sun (forward scattering; added, not multiplied, so a bright fog doesn't burn out to white)
    var lf = 1.0;
    var glow = vec3f(0.0);
    if (u.sun_dir.w > 0.5) {
        let sh = u.params.x;
        let g = u.sun_col.w;
        let vis = sun_vis(pos);
        let c = dot(normalize(pos), u.sun_dir.xyz);
        let base = hg(0.0, g);
        let peak = hg(1.0, g) / base - 1.0;
        let k = clamp((hg(c, g) / base - 1.0) / max(peak, 1e-3), 0.0, 1.0);
        lf = (1.0 - sh) + sh * vis;
        glow = u.sun_col.rgb * (sh * vis * k * k * 0.6 * g);
    }
    let base = u.fog_col.rgb * lf;
    // the lighting engine's lights (laser bolts as lines, explosions and engines as points). In the fog a light reaches
    // less far than on surfaces (env.volume bolt_reach round a bolt's path, point_reach round a point), and a light much smaller than the cell's depth
    // (far cells are hundreds of units deep) only lights its share of it: otherwise one bolt lit a whole far cell and the
    // horizon flared white with every shot
    // Only fog within 1500 of the camera is lit by them (fading from 800): far cells are hundreds of units deep, so a bolt
    // flying off lit a block of far fog and the mountains flashed with every shot
    // Nor the fog nearer the camera than env.volume's clear (default 300, fading in from half that): a bolt leaves the guns right next to it, and lit fog there
    // covers the whole screen. So a light only glows where it is, off to one side of the view.
    let near_w = smoothstep(u.height.z * 0.5, u.height.z + 1.0, dist) * (1.0 - smoothstep(800.0, 1500.0, dist));
    let n = select(0u, u32(u.amb.w), near_w > 0.0);
    let cell = max(slice_dist(f32(id.z) + u.slices.z + 0.5) - slice_dist(f32(id.z) + u.slices.z - 0.5), 1.0);
    var add = vec3f(0.0);
    for (var i = 0u; i < n; i = i + 1u) {
        let l = lights[i];
        let is_line = l.b.w > 0.5 && l.b.w < 1.5;
        let is_spot = l.b.w > 2.5;
        // (a point within 250 of the camera is the player's own muzzle flash or engine: it would light all the fog the
        // camera sits in, so the whole view brightened with every shot)
        if (!is_line && length(l.a.xyz) < 250.0) { continue; }
        // a light's reach is also kept under 0.15 x the cell's distance from the camera (about 9 degrees across): seen
        // from just behind, your own bolts' lit fog (80 round a bolt 150 away) covered half the screen; far off it is
        // the full reach
        let r = min(min(l.a.w, select(u.bolt.w, u.bolt.z, is_line)), max(dist * 0.15, 4.0));
        let cover = min(1.0, 2.0 * r / cell);
        var d: f32;
        let pa = pos - l.a.xyz;
        if (is_line) {
            let ba = l.b.xyz - l.a.xyz;
            let t = clamp(dot(pa, ba) / max(dot(ba, ba), 1e-4), 0.0, 1.0);
            d = length(pa - ba * t);
        } else {
            d = length(pa);
        }
        if (d < r) {
            var k = 1.0 - d / r;
            if (is_spot) {  // a lamp's cone: only the fog inside it (a beam through the haze)
                let bl = length(l.b.xyz);
                let outer = bl - 1.0;
                let c = dot(pa / max(d, 1e-3), l.b.xyz / bl);
                k = k * smoothstep(outer, outer + (1.0 - outer) * 0.7, c);
            }
            add = add + l.col.rgb * (l.col.w * k * k * cover);
        }
    }
    // a soft cap, the hue kept: however many bolts pile up, they add at most 0.4 x lights (graphics: 0 - 1) to the
    // fog's light. A bolt is a small light next to the sun that lights the rest of the fog, so it only tints it
    add = add * near_w;
    let am = max(max(add.r, add.g), add.b);
    if (am > 1e-5) { add = add * (0.4 * u.params.y * (1.0 - exp(-am)) / am); }
    // only what stays put in the world goes through the history; the sun glow (it turns with the view) and the lights
    // (they move fast) are added after it, so they don't smear or fade in and out
    var v = vec4f(base, sigma);
    if (u.shadow_info.w > 0.5) {
        // where this point was in the last frame's grid
        let pv = vec3f(dot(u.prev_view[0].xyz, w) + u.prev_view[0].w, dot(u.prev_view[1].xyz, w) + u.prev_view[1].w,
                       dot(u.prev_view[2].xyz, w) + u.prev_view[2].w);
        let clip = vec4f(pv, 1.0) * u.prev_proj;
        if (clip.w > 1e-4 && -pv.z > u.slices.x) {
            let ndc = clip.xy / clip.w;
            let puv = vec2f(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            let pz = log(-pv.z / u.slices.x) / u.slices.y;
            if (all(puv >= vec2f(0.0)) && all(puv <= vec2f(1.0)) && pz <= 1.0) {
                let h = textureSampleLevel(history, lin, vec3f(puv, pz), 0.0);
                v = mix(v, h, u.noise.w);
            }
        }
    }
    textureStore(out_tex, vec3i(id), v);
    textureStore(lit_tex, vec3i(id), vec4f(v.rgb + glow + add, v.a));
}
)";

// integrate: each column front to back: rgb the light gathered, a the transmittance left, at each slice's far edge
const char* kIntegrate = R"(
@group(0) @binding(1) var inj: texture_3d<f32>;
@group(0) @binding(2) var out_tex: texture_storage_3d<rgba16float, write>;

@compute @workgroup_size(8, 8, 1)
fn main(@builtin(global_invocation_id) id: vec3u) {
    let dims = vec3u(u.grid.xyz);
    if (id.x >= dims.x || id.y >= dims.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / u.grid.xy;
    let k = length(view_ray(uv));  // (a slice's thickness along this ray)
    var s = vec3f(0.0);
    var t = 1.0;
    for (var z = 0u; z < dims.z; z = z + 1u) {
        let c = textureLoad(inj, vec3i(vec3u(id.xy, z)), 0);
        let ds = (slice_dist(f32(z) + 1.0) - slice_dist(f32(z))) * k;
        let e = exp(-max(c.a, 0.0) * ds);
        s = s + t * c.rgb * (1.0 - e);
        t = t * e;
        textureStore(out_tex, vec3i(vec3u(id.xy, z)), vec4f(s, t));
    }
}
)";

// composite: picture x transmittance + the light gathered, at each pixel's depth (blend: one, src alpha)
const char* kComposite = R"(
@group(0) @binding(1) var depth_tex: texture_2d<f32>;
@group(0) @binding(2) var vol: texture_3d<f32>;
@group(0) @binding(3) var lin: sampler;
struct Light {
    a: vec4f,
    b: vec4f,
    col: vec4f,
};
@group(0) @binding(4) var<storage, read> lights: array<Light>;
@group(0) @binding(5) var cloud_tex: texture_2d<f32>;
@group(0) @binding(6) var cloud_dist: texture_2d<f32>;

// a laser bolt's glow in the fog: a tight halo round the bolt itself (about twice its width), as strong as the fog is
// thick, hidden behind what is nearer. rd: the pixel's view ray (unit), depth: the scene's view depth there
fn bolt_halo(rd: vec3f, depth: f32) -> vec3f {
    let n = u32(u.amb.w);
    let fogk = clamp(u.fog_col.w * 2000.0, 0.0, 1.0);
    let thick = fogk * u.bolt.x;
    let ethick = fogk * u.bolt2.x;
    if (thick <= 0.0 && ethick <= 0.0) { return vec3f(0.0); }
    var h = vec3f(0.0);
    for (var i = 0u; i < n; i = i + 1u) {
        let l = lights[i];
        if (l.b.w > 2.5) { continue; }  // (a spot: a ship's lamp has its glow sprite already)
        if (l.b.w < 0.5 || l.b.w > 1.5) {
            // a point light (engines, explosions, sparks): a round glow in the fog, env.volume engine_glow / engine_width
            let tp = dot(l.a.xyz, rd);
            // none within 20 of the camera (the game keeps a white light 1 in front of it, which made a white blob over
            // the middle of the screen), and at most 0.12 x its distance wide (about 7 degrees), so a glow near the
            // camera stays a glow. An engine's (b.x: its glow sprite's size, lighting.cpp) is engine_width % of that
            // size, so every ship's halo matches its own glow; explosions and sparks: 6% of their light's reach
            // (Dec 5 test bug 4: "the glow of the engines like this, only very minorly more intense from the fog";
            // a fixed 6 units covered a whole X-wing, and the light's reach (at least 30) left the transports too small)
            if (ethick <= 0.0 || tp <= 20.0 || -l.a.z > depth) { continue; }
            let pd2 = max(dot(l.a.xyz, l.a.xyz) - tp * tp, 0.0);
            let pw = min(select(l.a.w * 0.06, l.b.x * u.bolt2.y * 0.01, l.b.x > 0.0), tp * 0.12);
            h = h + l.col.rgb * (l.col.w * ethick * exp(-pd2 / (pw * pw)));
            continue;
        }
        if (thick <= 0.0) { continue; }
        let a = l.a.xyz;
        let ba = l.b.xyz - a;
        let A = dot(ba, ba);
        let B = dot(ba, rd);
        let den = A - B * B;
        var sp = 0.0;
        if (den > 1e-4) { sp = clamp((B * dot(a, rd) - dot(a, ba)) / den, 0.0, 1.0); }
        let q = a + ba * sp;
        let t = dot(q, rd);
        if (t <= 0.0 || -q.z > depth) { continue; }
        let d2 = max(dot(q, q) - t * t, 0.0);
        let w = min(u.bolt.y, t * 0.12);  // the halo's width (world units; a bolt is ~1.5 across), at most ~7 degrees
        h = h + l.col.rgb * (l.col.w * thick * exp(-d2 / (w * w)));
    }
    return h;
}

@vertex
fn vs_main(@builtin(vertex_index) i: u32) -> @builtin(position) vec4f {
    var p = array<vec2f, 3>(vec2f(-1.0, -1.0), vec2f(3.0, -1.0), vec2f(-1.0, 3.0));
    return vec4f(p[i], 0.0, 1.0);
}

fn is_sky(d: f32) -> bool {
    if (u.depth.z > 0.5) { return d <= u.depth.w; }
    return d >= u.depth.w;
}

fn fs_body(fp: vec4f) -> vec4f {
    let uv = (fp.xy - u.vp.xy) / u.vp.zw;
    if (any(uv < vec2f(0.0)) || any(uv > vec2f(1.0))) { return vec4f(0.0, 0.0, 0.0, 1.0); }
    let dims = vec2i(textureDimensions(depth_tex));
    let ip = clamp(vec2i(fp.xy), vec2i(0), dims - 1);
    let d = textureLoad(depth_tex, ip, 0).r;
    let sky = is_sky(d);
    var dist = u.slices.w;
    if (!sky) {
        let ndc = vec3f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, (d - u.depth.x) / u.depth.y);
        let v = vec4f(ndc, 1.0) * u.inv_proj;
        if (abs(v.w) > 1e-12) { dist = -v.z / v.w; }
    }
    let zf = slice_of(dist) * u.grid.z;  // (slice edges passed)
    let zc = clamp((zf - 0.5) / u.grid.z, 0.5 / u.grid.z, 1.0 - 0.5 / u.grid.z);
    let c = textureSampleLevel(vol, lin, vec3f(uv, zc), 0.0);
    var s = c.rgb;
    var t = c.a;
    if (zf < 1.0) {  // (inside the first slice)
        s = s * zf;
        t = mix(1.0, t, zf);
    }
    if (sky) {
        // the sky takes its share of the fog (env.volume sky), and always the light that bolts and explosions near the
        // camera put into the fog in front of it (within 1500): without that, lit fog showed only where mountains were
        // behind it, and the ridges flashed with every shot. (That light: what the fog up to 1500 holds over a plain fog.)
        let zn = clamp((slice_of(min(1500.0, u.slices.w)) * u.grid.z - 0.5) / u.grid.z, 0.5 / u.grid.z, 1.0 - 0.5 / u.grid.z);
        let cn = textureSampleLevel(vol, lin, vec3f(uv, zn), 0.0);
        let extra = max(cn.rgb - u.fog_col.rgb * (1.0 - cn.a), vec3f(0.0));
        s = mix(extra, s, u.params.z);
        t = mix(1.0, t, u.params.z);
    }
    // a little dither against banding in smooth fog
    let h = fract(sin(dot(fp.xy, vec2f(12.9898, 78.233))) * 43758.5453) - 0.5;
    s = max(s + vec3f(h / 255.0), vec3f(0.0));
    // the cloud layer: the fog in front of the cloud, the cloud, then what was behind it (scene and fog) by what the
    // cloud lets through
    if (u.cloud3.w > 0.5) {
        // a small blur over the cloud picture (its rays are jittered: alone each pixel is grainy)
        let ct = 1.0 / vec2f(textureDimensions(cloud_tex));
        var cl = textureSampleLevel(cloud_tex, lin, uv, 0.0) * 0.28;
        cl = cl + textureSampleLevel(cloud_tex, lin, uv + ct * vec2f(1.2, 0.4), 0.0) * 0.18;
        cl = cl + textureSampleLevel(cloud_tex, lin, uv + ct * vec2f(-0.4, 1.2), 0.0) * 0.18;
        cl = cl + textureSampleLevel(cloud_tex, lin, uv + ct * vec2f(-1.2, -0.4), 0.0) * 0.18;
        cl = cl + textureSampleLevel(cloud_tex, lin, uv + ct * vec2f(0.4, -1.2), 0.0) * 0.18;
        if (cl.a > 0.001) {
            let ctr = 1.0 - cl.a;  // what shows through
            let cdims = vec2i(textureDimensions(cloud_dist));
            let cip = clamp(vec2i(uv * vec2f(cdims)), vec2i(0), cdims - 1);
            let cdist = textureLoad(cloud_dist, cip, 0).r / length(view_ray(uv));
            let cz = clamp((slice_of(cdist) * u.grid.z - 0.5) / u.grid.z, 0.5 / u.grid.z, 1.0 - 0.5 / u.grid.z);
            let cf = textureSampleLevel(vol, lin, vec3f(uv, cz), 0.0);
            s = cf.rgb * cl.a + cf.a * cl.rgb + ctr * s;
            t = ctr * t;
        }
    }
    s = s + bolt_halo(normalize(view_ray(uv)), dist);
    if (u.params.w > 2.5) {  // debug 3: the clouds only (black = clear, white = solid cloud; all red = no cloud layer drawn)
        if (u.cloud3.w < 0.5) { return vec4f(0.6, 0.0, 0.0, 1.0); }
        let cl3 = textureSampleLevel(cloud_tex, lin, uv, 0.0);
        return vec4f(vec3f(cl3.a), 1.0);
    }
    if (u.params.w > 1.5) { return vec4f(s, 1.0); }            // debug 2: the fog's light only
    if (u.params.w > 0.5) { return vec4f(vec3f(1.0 - t), 1.0); }  // debug 1: how thick (white = no scene left)
    return vec4f(s, t);
}

@fragment
fn fs_main(@builtin(position) fp: vec4f) -> @location(0) vec4f {
    return fs_body(fp);
}
)";

// with a glow target (glow masks' bloom, gfx/bloom.cpp; the bloom runs after the fog): the glow is faded by the same
// transmittance as the picture, so lit windows don't shine through clouds and fog (thread "Fix bugs" 2026-12-05: Home
// One's windows showed as bright dots through the 3D cloud layer). %u = the glow target's location
const char* kCompositeGlow = R"(
struct GlowOut {
    @location(0) color: vec4f,
    @location(%u) glow: vec4f,
};

@fragment
fn fs_glow(@builtin(position) fp: vec4f) -> GlowOut {
    let c = fs_body(fp);
    return GlowOut(c, vec4f(0.0, 0.0, 0.0, c.a));
}
)";

// cloud noise, made once: a 64^3 tiling texture. r: Perlin-Worley (the shapes' base), g b a: Worley at three sizes
// (the edges' erosion). Tiles in all three directions, so the clouds repeat every "shape size" x 8 at the largest
const char* kNoise = R"(
@group(0) @binding(1) var noise_out: texture_storage_3d<rgba8unorm, write>;

fn pcg3(v0: vec3u) -> vec3u {
    var v = v0 * 1664525u + 1013904223u;
    v.x = v.x + v.y * v.z; v.y = v.y + v.z * v.x; v.z = v.z + v.x * v.y;
    v = v ^ (v >> vec3u(16u));
    v.x = v.x + v.y * v.z; v.y = v.y + v.z * v.x; v.z = v.z + v.x * v.y;
    return v;
}
fn hash3(c: vec3i) -> vec3f { return vec3f(pcg3(vec3u(c))) / 4294967296.0; }
fn wrapc(c: vec3i, n: i32) -> vec3i { return ((c % vec3i(n)) + vec3i(n)) % vec3i(n); }
fn worley(p: vec3f, n: i32) -> f32 {
    let q = p * f32(n);
    let c = vec3i(floor(q));
    let f = q - floor(q);
    var md = 1.0;
    for (var z = -1; z <= 1; z = z + 1) {
        for (var y = -1; y <= 1; y = y + 1) {
            for (var x = -1; x <= 1; x = x + 1) {
                let o = vec3i(x, y, z);
                let fp = hash3(wrapc(c + o, n)) + vec3f(o);
                let dd = fp - f;
                md = min(md, dot(dd, dd));
            }
        }
    }
    return clamp(1.0 - sqrt(md), 0.0, 1.0);
}
fn vnoise3(p: vec3f, n: i32) -> f32 {
    let q = p * f32(n);
    let c = vec3i(floor(q));
    let f = q - floor(q);
    let w = f * f * (3.0 - 2.0 * f);
    let a = hash3(wrapc(c, n)).x;
    let b = hash3(wrapc(c + vec3i(1, 0, 0), n)).x;
    let cc = hash3(wrapc(c + vec3i(0, 1, 0), n)).x;
    let d = hash3(wrapc(c + vec3i(1, 1, 0), n)).x;
    let e = hash3(wrapc(c + vec3i(0, 0, 1), n)).x;
    let g = hash3(wrapc(c + vec3i(1, 0, 1), n)).x;
    let h = hash3(wrapc(c + vec3i(0, 1, 1), n)).x;
    let k = hash3(wrapc(c + vec3i(1, 1, 1), n)).x;
    return mix(mix(mix(a, b, w.x), mix(cc, d, w.x), w.y), mix(mix(e, g, w.x), mix(h, k, w.x), w.y), w.z);
}

@compute @workgroup_size(4, 4, 4)
fn main(@builtin(global_invocation_id) id: vec3u) {
    if (any(id >= vec3u(64u))) { return; }
    let p = (vec3f(id) + 0.5) / 64.0;
    let pf = (vnoise3(p, 4) * 0.5 + vnoise3(p, 8) * 0.25 + vnoise3(p, 16) * 0.125 + vnoise3(p, 32) * 0.0625) / 0.9375;
    let w1 = worley(p, 4) * 0.625 + worley(p, 8) * 0.25 + worley(p, 16) * 0.125;
    let pw = clamp(pf * (1.0 - w1) * 0.6 + w1 * pf + 0.25 * w1, 0.0, 1.0);  // Perlin billows cut by Worley cells
    let g = worley(p, 8) * 0.625 + worley(p, 16) * 0.25 + worley(p, 32) * 0.125;
    let b = worley(p, 16) * 0.625 + worley(p, 32) * 0.375;
    let a = worley(p, 32);
    textureStore(noise_out, vec3i(id), vec4f(pw, g, b, a));
}
)";

// the cloud layer, raymarched at part of the screen's size (fog_quality: half on high, a third on medium): per pixel
// the light it gathers (rgb) and the share of what is behind it that still shows (a), and how far its first cloud is
const char* kClouds = R"(
@group(0) @binding(1) var depth_tex: texture_2d<f32>;
@group(0) @binding(2) var noise_tex: texture_3d<f32>;
@group(0) @binding(3) var rep: sampler;
@group(0) @binding(4) var cloud_out: texture_storage_2d<rgba16float, write>;
@group(0) @binding(5) var dist_out: texture_storage_2d<r32float, write>;
@group(0) @binding(6) var prev_cloud: texture_2d<f32>;  // the last frame's picture (blended in: the jitter's grain averages out)
@group(0) @binding(7) var lin: sampler;
// the scene's distance over each cloud pixel (1e9: sky), this frame's and the last frame's: history from where the scene
// was nearer or farther then is dropped (a ship or walker against the clouds left see-through trails of itself)
@group(0) @binding(8) var scene_out: texture_storage_2d<r32float, write>;
@group(0) @binding(9) var prev_scene: texture_2d<f32>;

fn remap(x: f32, a: f32, b: f32, c: f32, d: f32) -> f32 { return c + (x - a) / max(b - a, 1e-5) * (d - c); }
fn rot2(p: vec2f, a: f32) -> vec2f { let c = cos(a); let s = sin(a); return vec2f(c * p.x - s * p.y, s * p.x + c * p.y); }
fn rot_world(d: vec3f) -> vec3f { return vec3f(dot(u.inv_view[0].xyz, d), dot(u.inv_view[1].xyz, d), dot(u.inv_view[2].xyz, d)); }
fn hgc(c: f32, g: f32) -> f32 { return (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-4), 1.5); }
fn sky_depth(d: f32) -> bool {
    if (u.depth.z > 0.5) { return d <= u.depth.w; }
    return d >= u.depth.w;
}
// the distance along the (unit) ray to the scene at a target pixel (1e9: sky)
fn scene_t(fp: vec2f, uv: vec2f, rlen: f32) -> f32 {
    let dims = vec2i(textureDimensions(depth_tex));
    let ip = clamp(vec2i(fp), vec2i(0), dims - 1);
    let d = textureLoad(depth_tex, ip, 0).r;
    if (sky_depth(d)) { return 1e9; }
    let ndc = vec3f(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, (d - u.depth.x) / u.depth.y);
    let v = vec4f(ndc, 1.0) * u.inv_proj;
    if (abs(v.w) < 1e-12) { return 1e9; }
    return (-v.z / v.w) * rlen;
}

// the cloud's density at a world point (0 - 1), t: its distance from the camera
fn cloud_density(p: vec3f, t: f32, detail: bool) -> f32 {
    let h = (p.y - u.cloud0.x) / max(u.cloud0.y - u.cloud0.x, 1.0);
    if (h <= 0.0 || h >= 1.0) { return 0.0; }
    let q = vec3f(p.x + u.cloud1.y, p.y, p.z + u.cloud1.z) * u.cloud1.x;
    // where there is cloud at all: a big slow pattern, scaled by the cover
    let evo = u.cloud0.w;  // the shapes slowly change (env.volume cloud_motion): the noise slides through its third axis
    // where there is cloud: two big patterns at unrelated sizes and angles, so the layout never visibly repeats (one
    // 64^3 noise tile every few thousand units made a grid of the same blobs)
    let w1 = textureSampleLevel(noise_tex, rep, vec3f(rot2(q.xz, 0.0) * 0.113, 0.37 + evo * 0.25).xzy, 0.0);
    let w2 = textureSampleLevel(noise_tex, rep, vec3f(rot2(q.xz, 1.1) * 0.0417, 0.71 - evo * 0.15).xzy, 0.0);
    let wm = clamp(w1.r * 0.55 + w2.r * 0.45 + (w2.g - 0.5) * 0.5, 0.0, 1.0);
    let cov = clamp(u.cloud0.z * mix(0.35, 1.6, wm), 0.0, 1.0);
    if (cov <= 0.002) { return 0.0; }
    // the shapes: the noise at two sizes and angles, the smaller one bent by the bigger (domain warp)
    let qa = q + vec3f(w2.g - 0.5, 0.0, w2.b - 0.5) * 0.8;
    let n = textureSampleLevel(noise_tex, rep, qa + vec3f(0.0, evo, 0.0), 0.0);
    let qb = vec3f(rot2(q.xz, 2.3) * 0.43, q.y * 0.43 + evo * 0.6).xzy;
    let n2 = textureSampleLevel(noise_tex, rep, qb, 0.0);
    let wf = n.g * 0.625 + n.b * 0.25 + n.a * 0.125;
    var b = remap(mix(n.r, n2.r, 0.4), wf - 1.0, 1.0, 0.0, 1.0);
    // flat-ish underside, rounded tops
    b = b * smoothstep(0.0, 0.12, h) * (1.0 - smoothstep(0.55, 1.0, h));
    var d = clamp(remap(b, 1.0 - cov, 1.0, 0.0, 1.0), 0.0, 1.0) * cov;
    let det = u.cloud1.w;
    if (detail && d > 0.0 && det > 0.0) {
        // over 1 the detail gets finer (up to 2.5 x smaller) as well as stronger
        let fine = 1.0 + 0.5 * max(det - 1.0, 0.0);
        let qd = vec3f(rot2(qa.xz, 0.7), qa.y).xzy;
        let dn = textureSampleLevel(noise_tex, rep, qd * (5.0 * fine) + vec3f(evo * 2.0, -evo * 3.0, 0.0), 0.0);
        let df = dn.g * 0.625 + dn.b * 0.25 + dn.a * 0.125;
        let er = mix(df, 1.0 - df, clamp(h * 4.0, 0.0, 1.0));  // wisps underneath, billows above
        let k = 0.4 * min(det, 1.0) + 0.15 * max(det - 1.0, 0.0);  // (at most 0.85)
        d = clamp(remap(d, er * k, 1.0, 0.0, 1.0), 0.0, 1.0);
    }
    return d * (1.0 - smoothstep(u.cloud3.z * 0.55, u.cloud3.z, t));
}

// the flashes' light at a world point (big_bolt.cpp's bolts coming through the clouds)
fn flash_light(p: vec3f) -> vec3f {
    var s = vec3f(0.0);
    let n = min(u32(u.cflash_n.x), 8u);
    for (var i = 0u; i < n; i = i + 1u) {
        let a = u.cflash[i * 2u];
        let c = u.cflash[i * 2u + 1u];
        let f = max(1.0 - length(p - a.xyz) / max(a.w, 1.0), 0.0);
        s = s + c.rgb * (c.w * f * f);
    }
    return s;
}

@compute @workgroup_size(8, 8, 1)
fn main(@builtin(global_invocation_id) id: vec3u) {
    let dims = vec2u(u.cloud3.xy);
    if (id.x >= dims.x || id.y >= dims.y) { return; }
    let uv = (vec2f(id.xy) + 0.5) / vec2f(dims);
    let ray = view_ray(uv);
    let rlen = length(ray);
    // the nearest scene point over this pixel's block (so a cloud never covers the edge of a nearer ship or hill)
    let blk = u.vp.zw / vec2f(dims);
    let fp = u.vp.xy + uv * u.vp.zw;
    var ts = scene_t(fp, uv, rlen);
    ts = min(ts, scene_t(fp + blk * vec2f(-0.3, -0.3), uv, rlen));
    ts = min(ts, scene_t(fp + blk * vec2f(0.3, -0.3), uv, rlen));
    ts = min(ts, scene_t(fp + blk * vec2f(-0.3, 0.3), uv, rlen));
    ts = min(ts, scene_t(fp + blk * vec2f(0.3, 0.3), uv, rlen));
    textureStore(scene_out, vec2i(id.xy), vec4f(ts, 0.0, 0.0, 0.0));
    let dir = normalize(rot_world(ray / rlen));
    let cam = vec3f(u.inv_view[0].w, u.inv_view[1].w, u.inv_view[2].w);
    let base = u.cloud0.x;
    let top = u.cloud0.y;
    var t0 = 0.0;
    var t1 = 0.0;
    if (abs(dir.y) < 1e-4) {
        if (cam.y > base && cam.y < top) { t1 = u.cloud3.z; }
    } else {
        let a = (base - cam.y) / dir.y;
        let b = (top - cam.y) / dir.y;
        t0 = max(min(a, b), 0.0);
        t1 = max(a, b);
    }
    t1 = min(t1, min(ts, u.cloud3.z));
    if (t1 <= t0) {
        textureStore(cloud_out, vec2i(id.xy), vec4f(0.0));
        textureStore(dist_out, vec2i(id.xy), vec4f(1e9, 0.0, 0.0, 0.0));
        return;
    }
    let steps = u32(u.cloud3.w);
    let dt = max((t1 - t0) / f32(steps), 8.0);
    // a different offset every frame (blended over frames below), so no pixel keeps its own grain
    let jit = fract(52.9829189 * fract(dot(vec2f(id.xy), vec2f(0.06711056, 0.00583715))) + f32(u32(u.grid.w) % 64u) * 0.618034);
    let sun_on = u.sun_dir.w > 0.5;
    let ls = normalize(rot_world(u.sun_dir.xyz));
    let cs = dot(dir, ls);
    let phase = min(mix(hgc(cs, 0.6), hgc(cs, -0.25), 0.4), 3.0);  // the silver lining toward the sun, softer away
    let sig = u.cloud2.w;
    let thick = max(top - base, 1.0);
    var s = vec3f(0.0);
    var tr = 1.0;
    var first = 1e9;
    var t = t0 + jit * dt;
    for (var i = 0u; i < steps; i = i + 1u) {
        if (t > t1) { break; }
        let p = cam + dir * t;
        let dens = cloud_density(p, t, true);
        if (dens > 0.0) {
            if (first > 1e8) { first = t; }
            let sg = dens * sig;
            // toward the sun: how much cloud is in the way (self-shadow)
            var od = 0.0;
            if (sun_on) {
                var lt = 0.0;
                var lstep = thick * 0.04;
                for (var j = 0; j < 5; j = j + 1) {
                    lt = lt + lstep;
                    od = od + cloud_density(p + ls * lt, t, j < 2) * sig * lstep;
                    lstep = lstep * 1.8;
                }
            }
            let hh = clamp((p.y - base) / thick, 0.0, 1.0);
            let sunl = select(vec3f(0.0), u.sun_col.rgb * (exp(-od) * phase + 0.3 * exp(-od * 0.25)), sun_on);
            let amb = u.amb.rgb * mix(0.55, 1.15, hh);
            let lit = u.cloud2.rgb * (sunl + amb + flash_light(p));
            let e = exp(-sg * dt);
            s = s + tr * lit * (1.0 - e);
            tr = tr * e;
            if (tr < 0.01) { tr = 0.0; break; }
        }
        t = t + dt;
    }
    // stored: the light and the cover (1 - what shows through; 0 = none, so a new, empty picture is clear sky)
    var c = vec4f(s, 1.0 - tr);
    if (u.shadow_info.w > 0.5) {  // the last frame's, where this point was then (as the fog's history)
        let rd = select(0.5 * (t0 + t1), first, first < 1e8);
        let w = cam + dir * rd;
        let pv = vec3f(dot(u.prev_view[0].xyz, w) + u.prev_view[0].w, dot(u.prev_view[1].xyz, w) + u.prev_view[1].w,
                       dot(u.prev_view[2].xyz, w) + u.prev_view[2].w);
        let clip = vec4f(pv, 1.0) * u.prev_proj;
        if (clip.w > 1e-4) {
            let ndc = clip.xy / clip.w;
            let puv = vec2f(ndc.x * 0.5 + 0.5, 0.5 - ndc.y * 0.5);
            if (all(puv >= vec2f(0.0)) && all(puv <= vec2f(1.0))) {
                // the 2 x 2 texels the history is filtered from: all saw the scene as this pixel does (all sky, or
                // all within 10% of this distance), else no history (a fresh, grainier pixel for a few frames)
                let pd = vec2i(textureDimensions(prev_scene));
                let pc = vec2i(floor(puv * vec2f(pd) - 0.5));
                var same = true;
                for (var k = 0; k < 4; k = k + 1) {
                    let q = clamp(pc + vec2i(k & 1, k >> 1), vec2i(0), pd - 1);
                    let pt = textureLoad(prev_scene, q, 0).r;
                    let skyNow = ts > 1e8;
                    let skyThen = pt > 1e8;
                    if (skyNow != skyThen || (!skyNow && abs(pt - ts) > 0.1 * ts)) { same = false; }
                }
                if (same) {
                    let h = textureSampleLevel(prev_cloud, lin, puv, 0.0);
                    c = mix(c, h, 0.88);
                }
            }
        }
    }
    textureStore(cloud_out, vec2i(id.xy), c);
    textureStore(dist_out, vec2i(id.xy), vec4f(first, 0.0, 0.0, 0.0));
}
)";

struct Uniforms {
    float invProj[16];
    float proj[16];
    float prevProj[16];
    float vp[4];
    float depth[4];
    float grid[4];
    float slices[4];
    float fogCol[4];
    float height[4];
    float noise[4];
    float sunDir[4];
    float sunCol[4];
    float amb[4];
    float params[4];
    float invView[3][4];
    float prevView[3][4];
    float shadow[6][4];
    float shadowInfo[4];
    float bolt[4];  // the bolts in the fog: halo strength, halo width, reach round a bolt, reach round a point light
    float bolt2[4];  // point lights' (engines') glow strength and width
    float cloud[4][4];  // the cloud layer (kCommon's cloud0 - cloud3)
    float cflash[16][4];  // flashes in the clouds (setCloudFlashes): 2 rows each
    float cflashN[4];     // x: how many
};
static_assert(sizeof(Uniforms) == 944);

constexpr u32 kSlots = 2;      // world passes a frame (each its own grid and history)
constexpr u32 kMaxLights = 64;  // of the lighting engine's list (nearest first)

// ---- render worker --------------------------------------------------------------------------------------------------

struct Grid {
    u32 w = 0, h = 0, d = 0;
    wgpu::Texture inj[2], lit, integ;  // inj: this frame's and the last (history); lit: + glow and lights
    wgpu::TextureView injV[2], litV, integV;
    u32 cw = 0, ch = 0;           // the cloud picture's size
    wgpu::Texture cloud[2], cdist;  // rgb light + a cover (this frame's and the last); the first cloud's distance
    wgpu::TextureView cloudV[2], cdistV;
    wgpu::Texture cscene[2];        // the scene's distance per cloud pixel (this frame's and the last: history check)
    wgpu::TextureView csceneV[2];
    u32 cloudCur = 0;               // which cloud picture is this frame's (the composite reads it)
};

struct Worker {
    bool init = false;
    wgpu::Sampler lin, shadowOff, shadowCmp;  // (shadowOff: always lit, for the stand-in map)
    wgpu::Texture shadowDummy;
    wgpu::TextureView shadowDummyV;
    wgpu::BindGroupLayout injBgl, intBgl, compBgl;
    wgpu::ComputePipeline inject, integrate, noise, clouds;
    wgpu::BindGroupLayout noiseBgl, cloudBgl;
    wgpu::Sampler rep;               // (repeating: the cloud noise)
    wgpu::Texture noiseTex;
    wgpu::TextureView noiseV;
    bool noiseMade = false;
    std::unordered_map<u64, wgpu::RenderPipeline> pipes;  // by target layout and debug (replace) or not (blend)
    Grid grid[kSlots];
    bool ready[kSlots] = {};  // the slot's grid was integrated (the composite may read it)
};
Worker s_w;

wgpu::ShaderModule shaderModule(const wgpu::Device& dev, const char* body, const char* label) {
    const std::string code = std::string(kCommon) + body;
    wgpu::ShaderSourceWGSL wgsl{};
    wgsl.code = code.c_str();
    const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = label};
    return dev.CreateShaderModule(&md);
}

void workerInit(const wgpu::Device& dev) {
    if (s_w.init) return;
    s_w.init = true;
    const wgpu::SamplerDescriptor sd{.label = "fog volume",
                                     .addressModeU = wgpu::AddressMode::ClampToEdge,
                                     .addressModeV = wgpu::AddressMode::ClampToEdge,
                                     .addressModeW = wgpu::AddressMode::ClampToEdge,
                                     .magFilter = wgpu::FilterMode::Linear,
                                     .minFilter = wgpu::FilterMode::Linear};
    s_w.lin = dev.CreateSampler(&sd);
    const wgpu::SamplerDescriptor off{.label = "fog shadow off", .compare = wgpu::CompareFunction::Always};
    s_w.shadowOff = dev.CreateSampler(&off);
    const wgpu::SamplerDescriptor cmp{.label = "fog shadow",
                                      .addressModeU = wgpu::AddressMode::ClampToEdge,
                                      .addressModeV = wgpu::AddressMode::ClampToEdge,
                                      .magFilter = wgpu::FilterMode::Linear,
                                      .minFilter = wgpu::FilterMode::Linear,
                                      .compare = wgpu::CompareFunction::Less};
    s_w.shadowCmp = dev.CreateSampler(&cmp);
    const wgpu::TextureDescriptor td{.label = "fog shadow dummy",
                                     .usage = wgpu::TextureUsage::TextureBinding,
                                     .size = {1, 1, 1},
                                     .format = wgpu::TextureFormat::Depth32Float};
    s_w.shadowDummy = dev.CreateTexture(&td);
    const wgpu::TextureViewDescriptor vd{.label = "fog shadow dummy",
                                         .dimension = wgpu::TextureViewDimension::e2DArray,
                                         .arrayLayerCount = 1};
    s_w.shadowDummyV = s_w.shadowDummy.CreateView(&vd);

    const auto uniform = [](u32 b, wgpu::ShaderStage s) {
        return wgpu::BindGroupLayoutEntry{
            .binding = b, .visibility = s, .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(Uniforms)}};
    };
    const auto tex3d = [](u32 b, wgpu::ShaderStage s, wgpu::TextureSampleType t) {
        return wgpu::BindGroupLayoutEntry{.binding = b, .visibility = s, .texture = {.sampleType = t, .viewDimension = wgpu::TextureViewDimension::e3D}};
    };
    const auto store3d = [](u32 b) {
        return wgpu::BindGroupLayoutEntry{.binding = b,
                                          .visibility = wgpu::ShaderStage::Compute,
                                          .storageTexture = {.access = wgpu::StorageTextureAccess::WriteOnly,
                                                             .format = wgpu::TextureFormat::RGBA16Float,
                                                             .viewDimension = wgpu::TextureViewDimension::e3D}};
    };
    constexpr auto C = wgpu::ShaderStage::Compute;
    constexpr auto F = wgpu::ShaderStage::Fragment;
    {
        const wgpu::BindGroupLayoutEntry e[8] = {
            uniform(0, C),
            {.binding = 1, .visibility = C, .buffer = {.type = wgpu::BufferBindingType::ReadOnlyStorage, .minBindingSize = 48}},
            {.binding = 2,
             .visibility = C,
             .texture = {.sampleType = wgpu::TextureSampleType::Depth, .viewDimension = wgpu::TextureViewDimension::e2DArray}},
            {.binding = 3, .visibility = C, .sampler = {.type = wgpu::SamplerBindingType::Comparison}},
            tex3d(4, C, wgpu::TextureSampleType::Float),
            {.binding = 5, .visibility = C, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
            store3d(6),
            store3d(7),
        };
        const wgpu::BindGroupLayoutDescriptor d{.label = "fog inject", .entryCount = 8, .entries = e};
        s_w.injBgl = dev.CreateBindGroupLayout(&d);
        const wgpu::PipelineLayoutDescriptor pld{.label = "fog inject", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.injBgl};
        const wgpu::ComputePipelineDescriptor cd{.label = "fog inject",
                                                 .layout = dev.CreatePipelineLayout(&pld),
                                                 .compute = {.module = shaderModule(dev, kInject, "fog inject"), .entryPoint = "main"}};
        s_w.inject = dev.CreateComputePipeline(&cd);
    }
    {
        const wgpu::BindGroupLayoutEntry e[3] = {uniform(0, C), tex3d(1, C, wgpu::TextureSampleType::UnfilterableFloat), store3d(2)};
        const wgpu::BindGroupLayoutDescriptor d{.label = "fog integrate", .entryCount = 3, .entries = e};
        s_w.intBgl = dev.CreateBindGroupLayout(&d);
        const wgpu::PipelineLayoutDescriptor pld{.label = "fog integrate", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.intBgl};
        const wgpu::ComputePipelineDescriptor cd{.label = "fog integrate",
                                                 .layout = dev.CreatePipelineLayout(&pld),
                                                 .compute = {.module = shaderModule(dev, kIntegrate, "fog integrate"), .entryPoint = "main"}};
        s_w.integrate = dev.CreateComputePipeline(&cd);
    }
    {
        const wgpu::BindGroupLayoutEntry e[7] = {
            uniform(0, F),
            {.binding = 1,
             .visibility = F,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat, .viewDimension = wgpu::TextureViewDimension::e2D}},
            tex3d(2, F, wgpu::TextureSampleType::Float),
            {.binding = 3, .visibility = F, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
            {.binding = 4, .visibility = F, .buffer = {.type = wgpu::BufferBindingType::ReadOnlyStorage, .minBindingSize = 48}},
            {.binding = 5, .visibility = F, .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 6,
             .visibility = F,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat, .viewDimension = wgpu::TextureViewDimension::e2D}},
        };
        const wgpu::BindGroupLayoutDescriptor d{.label = "fog composite", .entryCount = 7, .entries = e};
        s_w.compBgl = dev.CreateBindGroupLayout(&d);
    }
    // the cloud noise (made once) and the cloud march
    {
        const wgpu::SamplerDescriptor rd{.label = "fog cloud noise",
                                         .addressModeU = wgpu::AddressMode::Repeat,
                                         .addressModeV = wgpu::AddressMode::Repeat,
                                         .addressModeW = wgpu::AddressMode::Repeat,
                                         .magFilter = wgpu::FilterMode::Linear,
                                         .minFilter = wgpu::FilterMode::Linear};
        s_w.rep = dev.CreateSampler(&rd);
        const wgpu::TextureDescriptor nd{.label = "fog cloud noise",
                                         .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::StorageBinding,
                                         .dimension = wgpu::TextureDimension::e3D,
                                         .size = {64, 64, 64},
                                         .format = wgpu::TextureFormat::RGBA8Unorm};
        s_w.noiseTex = dev.CreateTexture(&nd);
        s_w.noiseV = s_w.noiseTex.CreateView();
        const wgpu::BindGroupLayoutEntry e[2] = {
            uniform(0, C),
            {.binding = 1,
             .visibility = C,
             .storageTexture = {.access = wgpu::StorageTextureAccess::WriteOnly,
                                .format = wgpu::TextureFormat::RGBA8Unorm,
                                .viewDimension = wgpu::TextureViewDimension::e3D}},
        };
        const wgpu::BindGroupLayoutDescriptor d{.label = "fog cloud noise", .entryCount = 2, .entries = e};
        s_w.noiseBgl = dev.CreateBindGroupLayout(&d);
        const wgpu::PipelineLayoutDescriptor pld{.label = "fog cloud noise", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.noiseBgl};
        const wgpu::ComputePipelineDescriptor cd{.label = "fog cloud noise",
                                                 .layout = dev.CreatePipelineLayout(&pld),
                                                 .compute = {.module = shaderModule(dev, kNoise, "fog cloud noise"), .entryPoint = "main"}};
        s_w.noise = dev.CreateComputePipeline(&cd);
    }
    {
        const wgpu::BindGroupLayoutEntry e[10] = {
            uniform(0, C),
            {.binding = 1,
             .visibility = C,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat, .viewDimension = wgpu::TextureViewDimension::e2D}},
            tex3d(2, C, wgpu::TextureSampleType::Float),
            {.binding = 3, .visibility = C, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
            {.binding = 4,
             .visibility = C,
             .storageTexture = {.access = wgpu::StorageTextureAccess::WriteOnly,
                                .format = wgpu::TextureFormat::RGBA16Float,
                                .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 5,
             .visibility = C,
             .storageTexture = {.access = wgpu::StorageTextureAccess::WriteOnly,
                                .format = wgpu::TextureFormat::R32Float,
                                .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 6, .visibility = C, .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 7, .visibility = C, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
            {.binding = 8,
             .visibility = C,
             .storageTexture = {.access = wgpu::StorageTextureAccess::WriteOnly,
                                .format = wgpu::TextureFormat::R32Float,
                                .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 9,
             .visibility = C,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat, .viewDimension = wgpu::TextureViewDimension::e2D}},
        };
        const wgpu::BindGroupLayoutDescriptor d{.label = "fog clouds", .entryCount = 10, .entries = e};
        s_w.cloudBgl = dev.CreateBindGroupLayout(&d);
        const wgpu::PipelineLayoutDescriptor pld{.label = "fog clouds", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.cloudBgl};
        const wgpu::ComputePipelineDescriptor cd{.label = "fog clouds",
                                                 .layout = dev.CreatePipelineLayout(&pld),
                                                 .compute = {.module = shaderModule(dev, kClouds, "fog clouds"), .entryPoint = "main"}};
        s_w.clouds = dev.CreateComputePipeline(&cd);
    }
}

// the cloud picture (1 x 1 while there are no clouds: the composite still binds it)
void cloudTargets(const wgpu::Device& dev, Grid& g, u32 w, u32 h) {
    w = std::max(w, 1u), h = std::max(h, 1u);
    if (g.cw == w && g.ch == h && g.cloud[0]) return;
    g.cw = w, g.ch = h;
    const wgpu::TextureDescriptor cd{.label = "fog clouds",
                                     .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::StorageBinding,
                                     .size = {w, h, 1},
                                     .format = wgpu::TextureFormat::RGBA16Float};
    for (int i = 0; i < 2; i++) g.cloud[i] = dev.CreateTexture(&cd), g.cloudV[i] = g.cloud[i].CreateView();
    const wgpu::TextureDescriptor dd{.label = "fog cloud distance",
                                     .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::StorageBinding,
                                     .size = {w, h, 1},
                                     .format = wgpu::TextureFormat::R32Float};
    g.cdist = dev.CreateTexture(&dd);
    g.cdistV = g.cdist.CreateView();
    const wgpu::TextureDescriptor sd{.label = "fog cloud scene distance",
                                     .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::StorageBinding,
                                     .size = {w, h, 1},
                                     .format = wgpu::TextureFormat::R32Float};
    for (int i = 0; i < 2; i++) g.cscene[i] = dev.CreateTexture(&sd), g.csceneV[i] = g.cscene[i].CreateView();
}

void gridTargets(const wgpu::Device& dev, Grid& g, u32 w, u32 h, u32 d) {
    if (g.w == w && g.h == h && g.d == d && g.integ) return;
    g.w = w, g.h = h, g.d = d;
    const wgpu::TextureDescriptor td{.label = "fog grid",
                                     .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::StorageBinding,
                                     .dimension = wgpu::TextureDimension::e3D,
                                     .size = {w, h, d},
                                     .format = wgpu::TextureFormat::RGBA16Float};
    for (int i = 0; i < 2; i++) g.inj[i] = dev.CreateTexture(&td), g.injV[i] = g.inj[i].CreateView();
    g.lit = dev.CreateTexture(&td);
    g.litV = g.lit.CreateView();
    g.integ = dev.CreateTexture(&td);
    g.integV = g.integ.CreateView();
}

struct TaskPayload {
    aurora::gfx::Range uniforms, lights;
    u32 slot, w, h, d;
    u32 write;    // which inject texture this frame writes (the other holds the history)
    u32 shadows;  // 1: the lighting engine's shadow maps were drawn this pass
    u32 cw, ch;   // the cloud picture's size (0: no clouds this pass)
    WGPUTextureView depth;  // the depth so far (a reference held for the task: the cloud march stops at it)
};

void fogTask(const aurora::gfx::EncoderTaskContext& ctx, const wgpu::CommandEncoder& cmd, const void* payload, size_t size,
             void*) {
    if (size != sizeof(TaskPayload)) return;
    TaskPayload p;
    memcpy(&p, payload, sizeof p);
    const wgpu::TextureView depth = wgpu::TextureView::Acquire(p.depth);  // (released when the task ends)
    if (p.slot >= kSlots) return;
    workerInit(ctx.device);
    Grid& g = s_w.grid[p.slot];
    gridTargets(ctx.device, g, p.w, p.h, p.d);
    cloudTargets(ctx.device, g, p.cw, p.ch);
    if (p.cw && depth) {
        if (!s_w.noiseMade) {  // the cloud noise, once
            s_w.noiseMade = true;
            const wgpu::BindGroupEntry e[2] = {
                {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(Uniforms)},
                {.binding = 1, .textureView = s_w.noiseV},
            };
            const wgpu::BindGroupDescriptor d{.label = "fog cloud noise", .layout = s_w.noiseBgl, .entryCount = 2, .entries = e};
            const wgpu::ComputePassDescriptor cpd{.label = "fog cloud noise"};
            const wgpu::ComputePassEncoder pass = cmd.BeginComputePass(&cpd);
            pass.SetPipeline(s_w.noise);
            pass.SetBindGroup(0, ctx.device.CreateBindGroup(&d));
            pass.DispatchWorkgroups(16, 16, 16);
            pass.End();
        }
        g.cloudCur ^= 1;
        const wgpu::BindGroupEntry e[10] = {
            {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(Uniforms)},
            {.binding = 1, .textureView = depth},
            {.binding = 2, .textureView = s_w.noiseV},
            {.binding = 3, .sampler = s_w.rep},
            {.binding = 4, .textureView = g.cloudV[g.cloudCur]},
            {.binding = 5, .textureView = g.cdistV},
            {.binding = 6, .textureView = g.cloudV[g.cloudCur ^ 1]},
            {.binding = 7, .sampler = s_w.lin},
            {.binding = 8, .textureView = g.csceneV[g.cloudCur]},
            {.binding = 9, .textureView = g.csceneV[g.cloudCur ^ 1]},
        };
        const wgpu::BindGroupDescriptor d{.label = "fog clouds", .layout = s_w.cloudBgl, .entryCount = 10, .entries = e};
        const wgpu::ComputePassDescriptor cpd{.label = "fog clouds"};
        const wgpu::ComputePassEncoder pass = cmd.BeginComputePass(&cpd);
        pass.SetPipeline(s_w.clouds);
        pass.SetBindGroup(0, ctx.device.CreateBindGroup(&d));
        pass.DispatchWorkgroups((p.cw + 7) / 8, (p.ch + 7) / 8, 1);
        pass.End();
    }
    const u32 wr = p.write & 1, rd = wr ^ 1;
    wgpu::TextureView shadow = p.shadows ? lightbuf::shadowMaps() : wgpu::TextureView{};
    {
        const wgpu::BindGroupEntry e[8] = {
            {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(Uniforms)},
            {.binding = 1, .buffer = ctx.storageBuffer, .offset = p.lights.offset, .size = p.lights.size},
            {.binding = 2, .textureView = shadow ? shadow : s_w.shadowDummyV},
            {.binding = 3, .sampler = shadow ? s_w.shadowCmp : s_w.shadowOff},
            {.binding = 4, .textureView = g.injV[rd]},
            {.binding = 5, .sampler = s_w.lin},
            {.binding = 6, .textureView = g.injV[wr]},
            {.binding = 7, .textureView = g.litV},
        };
        const wgpu::BindGroupDescriptor d{.label = "fog inject", .layout = s_w.injBgl, .entryCount = 8, .entries = e};
        const wgpu::BindGroup bg = ctx.device.CreateBindGroup(&d);
        const wgpu::ComputePassDescriptor cpd{.label = "fog inject"};
        const wgpu::ComputePassEncoder pass = cmd.BeginComputePass(&cpd);
        pass.SetPipeline(s_w.inject);
        pass.SetBindGroup(0, bg);
        pass.DispatchWorkgroups((p.w + 3) / 4, (p.h + 3) / 4, (p.d + 3) / 4);
        pass.End();
    }
    {
        const wgpu::BindGroupEntry e[3] = {
            {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(Uniforms)},
            {.binding = 1, .textureView = g.litV},
            {.binding = 2, .textureView = g.integV},
        };
        const wgpu::BindGroupDescriptor d{.label = "fog integrate", .layout = s_w.intBgl, .entryCount = 3, .entries = e};
        const wgpu::BindGroup bg = ctx.device.CreateBindGroup(&d);
        const wgpu::ComputePassDescriptor cpd{.label = "fog integrate"};
        const wgpu::ComputePassEncoder pass = cmd.BeginComputePass(&cpd);
        pass.SetPipeline(s_w.integrate);
        pass.SetBindGroup(0, bg);
        pass.DispatchWorkgroups((p.w + 7) / 8, (p.h + 7) / 8, 1);
        pass.End();
    }
    s_w.ready[p.slot] = true;
}

struct DrawPayload {
    WGPUTextureView depth;  // a reference held for the draw
    aurora::gfx::Range uniforms, lights;
    u32 slot, debug;
};

wgpu::RenderPipeline& compositePipeline(const aurora::gfx::DrawContext& ctx, bool replace) {
    const auto& layout = ctx.layout;
    wgpu::RenderPipeline& pipe = s_w.pipes[layout.key * 2 + (replace ? 1 : 0)];
    if (pipe) return pipe;
    // the glow target, if this pass has one (not in the debug views): faded like the picture (kCompositeGlow)
    int glowAt = -1;
    for (u32 i = 0; i < layout.colorAttachmentCount && !replace; i++)
        if (i != aurora::gfx::SceneColorAttachmentIndex && layout.colorAttachments[i].semantic == aurora::gfx::ColorAttachmentSemantic::Glow)
            glowAt = int(i);
    std::string body = kComposite;
    if (glowAt >= 0) {
        char extra[512];
        std::snprintf(extra, sizeof extra, kCompositeGlow, unsigned(glowAt));
        body += extra;
    }
    const wgpu::ShaderModule module = shaderModule(ctx.device, body.c_str(), "fog composite");
    const wgpu::PipelineLayoutDescriptor pld{.label = "fog composite", .bindGroupLayoutCount = 1, .bindGroupLayouts = &s_w.compBgl};
    // the picture x the shader's alpha (transmittance) + its colour (the fog's light); alpha and other targets untouched
    const wgpu::BlendState blend{
        .color = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::One, .dstFactor = wgpu::BlendFactor::SrcAlpha},
        .alpha = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::Zero, .dstFactor = wgpu::BlendFactor::One},
    };
    std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
    for (u32 i = 0; i < layout.colorAttachmentCount; i++)
        targets[i] = {.format = layout.colorAttachments[i].format,
                      .writeMask = i == aurora::gfx::SceneColorAttachmentIndex
                                       ? wgpu::ColorWriteMask::Red | wgpu::ColorWriteMask::Green | wgpu::ColorWriteMask::Blue
                                       : wgpu::ColorWriteMask::None};
    if (!replace) targets[aurora::gfx::SceneColorAttachmentIndex].blend = &blend;
    // the glow x the shader's alpha (transmittance)
    const wgpu::BlendState glowBlend{
        .color = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::Zero, .dstFactor = wgpu::BlendFactor::SrcAlpha},
        .alpha = {.operation = wgpu::BlendOperation::Add, .srcFactor = wgpu::BlendFactor::Zero, .dstFactor = wgpu::BlendFactor::One},
    };
    if (glowAt >= 0) {
        targets[glowAt].writeMask = wgpu::ColorWriteMask::Red | wgpu::ColorWriteMask::Green | wgpu::ColorWriteMask::Blue;
        targets[glowAt].blend = &glowBlend;
    }
    const wgpu::FragmentState fs{.module = module,
                                 .entryPoint = glowAt >= 0 ? "fs_glow" : "fs_main",
                                 .targetCount = layout.colorAttachmentCount,
                                 .targets = targets.data()};
    const wgpu::DepthStencilState ds{
        .format = layout.depthStencilFormat, .depthWriteEnabled = false, .depthCompare = wgpu::CompareFunction::Always};
    const wgpu::RenderPipelineDescriptor rd{
        .label = "fog composite",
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

void fogDraw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size, void*) {
    if (size != sizeof(DrawPayload)) return;
    DrawPayload p;
    memcpy(&p, payload, sizeof p);
    const wgpu::TextureView depth = wgpu::TextureView::Acquire(p.depth);
    if (!depth || p.slot >= kSlots || !s_w.ready[p.slot] || !ctx.layout.colorAttachmentCount) return;
    workerInit(ctx.device);
    const wgpu::BindGroupEntry e[7] = {
        {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(Uniforms)},
        {.binding = 1, .textureView = depth},
        {.binding = 2, .textureView = s_w.grid[p.slot].integV},
        {.binding = 3, .sampler = s_w.lin},
        {.binding = 4, .buffer = ctx.storageBuffer, .offset = p.lights.offset, .size = p.lights.size},
        {.binding = 5, .textureView = s_w.grid[p.slot].cloudV[s_w.grid[p.slot].cloudCur]},
        {.binding = 6, .textureView = s_w.grid[p.slot].cdistV},
    };
    const wgpu::BindGroupDescriptor d{.label = "fog composite", .layout = s_w.compBgl, .entryCount = 7, .entries = e};
    const u32 w = ctx.layout.colorAttachments[0].width, h = ctx.layout.colorAttachments[0].height;
    pass.SetPipeline(compositePipeline(ctx, p.debug != 0));
    pass.SetBindGroup(0, ctx.device.CreateBindGroup(&d));
    pass.SetViewport(0.f, 0.f, float(w), float(h), 0.f, 1.f);
    pass.SetScissorRect(0, 0, w, h);
    pass.Draw(3);
}

// ---- game thread ----------------------------------------------------------------------------------------------------

using Clock = std::chrono::steady_clock;
aurora::gfx::EncoderTaskId s_taskType = aurora::gfx::InvalidEncoderTask;
aurora::gfx::DrawTypeId s_drawType = aurora::gfx::InvalidDrawType;
u64 s_lastLightPass = 0;  // lightbuf's pass counter when the fog last ran (only once per lighting pass)
u64 s_frame = ~0ull;      // gfx::frames() of the pass before
u32 s_passInFrame = 0;
u64 s_frameCount = 0;     // frames the fog ran (the slices' jitter)
Clock::time_point s_lastTime{};
double s_windX = 0, s_windZ = 0;  // the noise's drift so far (noise space)
Clock::time_point s_cloudTime{};
double s_cloudDX = 0, s_cloudDZ = 0;  // the clouds' drift so far (world units)
double s_cloudEvo = 0;                // how far their shapes have changed (noise units: 1 = a whole new set of shapes)
bool s_logged = false;
u32 s_logPasses = 0;
std::chrono::steady_clock::time_point s_nextLog{};

struct SlotState {
    bool valid = false;
    u32 w = 0, h = 0, d = 0;
    u32 write = 0;
    float view[12] = {};  // world -> view
    float proj[16] = {};
    float cam[3] = {};
};
SlotState s_slot[kSlots];

// the fog_passes debug logger (BUG-PLANS G: the bottom half of a letterboxed cinematic has no fog): once a scene,
// how often the fog was asked for in a letterboxed frame and how often the once-per-lighting-pass rule refused it
struct PassLog {
    u64 frame = ~0ull;
    bool letterbox = false, logged = false;
    u32 calls = 0, refused = 0;
} s_passLog;
void logFogPasses(bool refused) {
    PassLog& p = s_passLog;
    if (const u64 f = frames(); f != p.frame) {
        if (p.letterbox && !p.logged && p.frame != ~0ull && ext::logFlag("fog_passes")) {
            logf("fog", "letterboxed cinematic: the fog was asked for %u time(s) in a frame, %u refused (lighting pass "
                 "already used: that part of the picture has no fog)", p.calls, p.refused);
            p.logged = true;
        }
        p.letterbox = viXfbLines() < 400;
        if (!p.letterbox) p.logged = false;
        p.frame = f;
        p.calls = p.refused = 0;
    }
    p.calls++;
    p.refused += refused ? 1 : 0;
}

void gridSize(int quality, u32& w, u32& h, u32& d) {
    if (quality >= 3) w = 192, h = 108, d = 96;  // high
    else w = 128, h = 72, d = 64;                // medium
}

}  // namespace

// Dec 5 test bug 6 (3D clouds / haze not back after space): why the volume stops or starts drawing, once per change
// (custom levels; with engine_scripts\log.json fog_volume_stats)
static void noteSkip(const char* why) {
    static std::string s_last;
    if (s_last == why || !rt::ext::logFlag("fog_volume_stats")) return;
    s_last = why;
    rt::lua::log("fog volume: %s", why);
}

bool fogVolumeDraw() {
    using namespace rt::fogvol;
    if (kParked) return false;  // (fog_volume.h)
    const int quality = gfxsettings::fogQuality();
    if (quality < 2 || !levelRunning() || !env::active()) return false;
    const env::Fog fog = env::shownFog();
    const Volume vol = shown();
    // the fog, or only the cloud layer (fog off: over the layer in space, or a level without fog)
    const bool fogOn = fog.on && vol.density > 0.0;
    const bool cloudsOn = vol.clouds && gfxsettings::volumeClouds() && weather::cloudCover() > 0.01 &&
                          weather::clouds().top > weather::clouds().base;
    if (!vol.on) return noteSkip("not drawn: env.volume off"), false;
    if (!fogOn && !cloudsOn) return noteSkip("not drawn: no fog and no cloud cover"), false;
    noteSkip(fogOn ? (cloudsOn ? "drawing: fog and cloud layer" : "drawing: fog only") : "drawing: cloud layer only");
    const lightbuf::Frame& lb = lightbuf::last();
    logFogPasses(lb.pass == s_lastLightPass);
    if (lb.pass == s_lastLightPass) return false;  // (the lighting pass didn't run here)
    s_lastLightPass = lb.pass;
    if (aurora::gfx::is_offscreen()) return false;
    const auto& gx = aurora::gx::g_gxState;
    if (gx.projType != GX_PERSPECTIVE) return false;
    if (s_taskType == aurora::gfx::InvalidEncoderTask) {
        s_taskType = aurora::gfx::register_encoder_task_type({.label = "fog volume", .callback = fogTask});
        s_drawType = aurora::gfx::register_draw_type({.label = "fog volume", .draw = fogDraw});
    }

    // which pass of the frame (each keeps its own grid and history)
    const u64 frame = frames();
    s_passInFrame = frame == s_frame ? s_passInFrame + 1 : 0;
    const bool newFrame = frame != s_frame;
    s_frame = frame;
    const u32 slot = std::min(s_passInFrame, kSlots - 1);
    SlotState& st = s_slot[slot];
    const bool historyOk = s_passInFrame < kSlots;

    Uniforms u{};
    // the projection as Aurora's own vertex shaders get it (as lighting_draw.cpp), and its inverse
    auto proj = gx.proj;
    if constexpr (aurora::gx::UseReversedZ) proj.m2 = proj.m2 * aurora::Vec4<float>{-1.f, -1.f, -1.f, -1.f};
    else proj.m2 = proj.m2 + proj.m3;
    aurora::gx::apply_widescreen_scale(proj);
    float P[16];
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) P[r * 4 + c] = proj[r][c];
    if (!invert4(P, u.invProj)) return false;
    std::memcpy(u.proj, P, sizeof P);
    const auto& rv = gx.renderViewport;
    if (!(rv.width > 1.f) || !(rv.height > 1.f)) return false;
    u.vp[0] = rv.left, u.vp[1] = rv.top, u.vp[2] = rv.width, u.vp[3] = rv.height;
    const auto& vp = gx.logicalViewport;
    const bool rev = aurora::gx::UseReversedZ;
    u.depth[0] = rev ? 1.f - vp.zfar : vp.znear;
    u.depth[1] = vp.zfar - vp.znear;
    if (std::abs(u.depth[1]) < 1e-6f) return false;
    u.depth[2] = rev ? 1.f : 0.f;
    // the far end, and the sky: only the cleared depth (and what is drawn at it: the sky cube, the new ground past the far
    // clip). Far geometry is not cut off as sky at 0.8 of the far distance as the lighting engine does: that hard line made
    // the far mountains flicker between fogged and clear as the camera moved
    float projFar = 0.f;
    {
        const float z2 = P[10], z3 = P[11], w2 = P[14], w3 = P[15];
        if (z2 != 0.f) projFar = std::max(projFar, z3 / z2);
        if (z2 != w2) projFar = std::max(projFar, (z3 - w3) / (z2 - w2));
        u.depth[3] = rev ? 1e-5f : 1.f - 1e-5f;
    }
    const float nearD = 4.f;
    const float farD = (projFar > 100.f && projFar < 1e9f) ? std::min(projFar, 40000.f) : 40000.f;

    // the depth so far (the composite's pixels)
    aurora::gfx::ResolvedTargets out;
    if (!aurora::gfx::resolve_pass({.color = false, .depth = true}, out) || !out.depth) return false;

    u32 W, H, D;
    gridSize(quality, W, H, D);
    s_frameCount += newFrame ? 1 : 0;
    u.grid[0] = float(W), u.grid[1] = float(H), u.grid[2] = float(D), u.grid[3] = float(s_frameCount & 0xFFFF);
    u.slices[0] = nearD;
    u.slices[1] = std::log(farD / nearD);
    u.slices[2] = float(std::fmod(double(s_frameCount) * 0.6180339887, 1.0));
    u.slices[3] = farD;

    // the fog: the level's fog (as environment.cpp shows it now) turned into an extinction that reaches the same
    // thickness at its finish as the game's fog, but from the camera out (no clear ring the size of its start)
    const double span = std::max(fog.finish, 1.0);
    const double base = (fog.type == 2 ? 3.0 : 4.6) / span;
    u.fogCol[0] = fog.r / 255.f, u.fogCol[1] = fog.g / 255.f, u.fogCol[2] = fog.b / 255.f;
    u.fogCol[3] = fogOn ? float(base * vol.density) : 0.f;
    u.height[0] = float(vol.floor);
    u.height[1] = vol.falloff > 1.0 ? float(1.0 / vol.falloff) : 0.f;
    u.height[3] = float(vol.noise);
    {  // the wind's drift (real time, once per frame)
        const auto now = Clock::now();
        if (newFrame) {
            double dt = s_lastTime.time_since_epoch().count() ? std::chrono::duration<double>(now - s_lastTime).count() : 0.0;
            if (!(dt >= 0.0 && dt < 0.5)) dt = 0.0;
            s_windX += vol.windX * dt / vol.noiseSize;
            s_windZ += vol.windZ * dt / vol.noiseSize;
            s_windX = std::fmod(s_windX, 4096.0), s_windZ = std::fmod(s_windZ, 4096.0);
            s_lastTime = now;
        }
    }
    u.noise[0] = float(1.0 / vol.noiseSize);
    u.noise[1] = float(-s_windX), u.noise[2] = float(-s_windZ);
    u.noise[3] = 0.9f;

    // the sun, the lights and the shadows of this pass (the lighting engine)
    for (int c = 0; c < 3; c++) u.sunDir[c] = lb.sunDir[c], u.sunCol[c] = lb.sunCol[c], u.amb[c] = lb.ambient[c];
    u.sunDir[3] = lb.hasSun ? 1.f : 0.f;
    u.sunCol[3] = float(vol.glow);
    const u32 count = u32(std::min<size_t>(lb.lights.size(), kMaxLights));
    u.amb[3] = float(count);
    const int debug = std::clamp(gfxsettings::volumetricDebug(), 0, 3);
    u.params[0] = float(vol.shafts);
    u.params[1] = float(vol.lights * gfxsettings::lightStrength());
    u.height[2] = float(vol.clear);
    u.bolt[0] = float(vol.halo * gfxsettings::lightStrength()), u.bolt[1] = float(vol.haloWidth);
    u.bolt[2] = float(vol.boltReach), u.bolt[3] = float(vol.pointReach);
    u.bolt2[0] = float(vol.engineGlow * gfxsettings::lightStrength()), u.bolt2[1] = float(vol.engineWidth);
    // the cloud layer (weather.h's env.clouds: cover, base, top, shape size, colour), raymarched instead of the sheets
    u32 cw = 0, ch = 0;
    {
        const weather::Clouds wc = weather::clouds();
        // (fading out in the orbit look, where the planet's own clouds take over: terrain_draw.cpp)
        const rt::terrain::PlanetInfo planet = rt::terrain::planet();
        const double cover = weather::cloudCover();
        const double fade = 1.0 - (planet.on ? double(planet.orbitT) : 0.0);
        const double size = 3000.0 * std::clamp(wc.scale, 0.1, 10.0);
        if (newFrame) {
            const auto now = Clock::now();
            double dt = s_cloudTime.time_since_epoch().count() ? std::chrono::duration<double>(now - s_cloudTime).count() : 0.0;
            if (!(dt >= 0.0 && dt < 0.5)) dt = 0.0;
            s_cloudTime = now;
            const weather::Precip pr = weather::precip();  // (they drift with half the wind, as the sheets did)
            s_cloudDX = std::fmod(s_cloudDX - pr.windX * 0.5 * dt, size * 8.0);
            s_cloudDZ = std::fmod(s_cloudDZ - pr.windZ * 0.5 * dt, size * 8.0);
            s_cloudEvo = std::fmod(s_cloudEvo + vol.cloudMotion * 0.012 * dt, 8.0);  // (motion 1: new shapes in ~80 s)
        }
        if (cloudsOn && fade > 0.01) {
            const int div = quality >= 3 ? 2 : 3;
            cw = u32(std::max(1.f, rv.width / float(div))), ch = u32(std::max(1.f, rv.height / float(div)));
            u.cloud[0][0] = float(wc.base), u.cloud[0][1] = float(wc.top), u.cloud[0][2] = float(cover);
            u.cloud[0][3] = float(s_cloudEvo);
            u.cloud[1][0] = float(1.0 / size), u.cloud[1][1] = float(s_cloudDX), u.cloud[1][2] = float(s_cloudDZ);
            u.cloud[1][3] = float(vol.cloudDetail);
            u.cloud[2][0] = (wc.ownColour ? wc.r : 236) / 255.f, u.cloud[2][1] = (wc.ownColour ? wc.g : 238) / 255.f;
            u.cloud[2][2] = (wc.ownColour ? wc.b : 242) / 255.f, u.cloud[2][3] = float(0.04 * vol.cloudDensity * fade);
            u.cloud[3][0] = float(cw), u.cloud[3][1] = float(ch), u.cloud[3][2] = 45000.f;
            u.cloud[3][3] = quality >= 3 ? 64.f : 40.f;
            u32 n = 0;
            for (const CloudFlash& f : cloudFlashes()) {
                if (n >= kMaxCloudFlashes) break;
                for (int k = 0; k < 3; k++) u.cflash[n * 2][k] = f.pos[k], u.cflash[n * 2 + 1][k] = f.rgb[k];
                u.cflash[n * 2][3] = f.radius, u.cflash[n * 2 + 1][3] = f.brightness;
                n++;
            }
            u.cflashN[0] = float(n);
        }
    }
    u.params[2] = float(vol.sky);
    u.params[3] = float(debug);
    if (lb.shadows) {
        std::memcpy(u.shadow, lb.cascade, sizeof u.shadow);
        u.shadowInfo[0] = 1.f;
        u.shadowInfo[1] = lb.split;
        u.shadowInfo[2] = lb.reach;
    }
    // view -> world (the view's rotation is a pure rotation: its transpose)
    const float* V = lb.view;
    for (int i = 0; i < 3; i++) {
        for (int k = 0; k < 3; k++) u.invView[i][k] = V[k * 4 + i];
        u.invView[i][3] = -(V[0 * 4 + i] * V[3] + V[1 * 4 + i] * V[7] + V[2 * 4 + i] * V[11]);
    }
    const float cam[3] = {u.invView[0][3], u.invView[1][3], u.invView[2][3]};
    // the last frame's grid: same size, the camera not jumped (a cut, a respawn)
    bool history = historyOk && st.valid && st.w == W && st.h == H && st.d == D;
    if (history) {
        float jump = 0;
        for (int c = 0; c < 3; c++) jump += std::abs(cam[c] - st.cam[c]);
        if (!(jump < 3000.f)) history = false;
    }
    if (history) {
        std::memcpy(u.prevView, st.view, sizeof u.prevView);
        std::memcpy(u.prevProj, st.proj, sizeof u.prevProj);
        u.shadowInfo[3] = 1.f;
    }

    TaskPayload tp{};
    tp.uniforms = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&u), sizeof u);
    static const lightbuf::Light kNone{};
    tp.lights = count ? aurora::gfx::push_storage(reinterpret_cast<const uint8_t*>(lb.lights.data()), count * sizeof(lightbuf::Light))
                      : aurora::gfx::push_storage(reinterpret_cast<const uint8_t*>(&kNone), sizeof kNone);
    if (!tp.uniforms.size || !tp.lights.size) return false;
    tp.slot = slot, tp.w = W, tp.h = H, tp.d = D;
    tp.write = st.write ^ 1;
    tp.shadows = lb.shadows ? 1u : 0u;
    tp.cw = cw, tp.ch = ch;
    tp.depth = out.depth.Get();
    wgpuTextureViewAddRef(tp.depth);
    if (!aurora::gfx::push_encoder_task(s_taskType, &tp, sizeof tp)) {
        wgpuTextureViewRelease(tp.depth);
        return false;
    }
    st.write = tp.write;
    st.valid = true, st.w = W, st.h = H, st.d = D;
    std::memcpy(st.view, lb.view, sizeof st.view);
    std::memcpy(st.proj, P, sizeof st.proj);
    for (int c = 0; c < 3; c++) st.cam[c] = cam[c];

    DrawPayload dp{out.depth.Get(), tp.uniforms, tp.lights, slot, u32(debug)};
    wgpuTextureViewAddRef(dp.depth);
    if (!aurora::gfx::push_custom_draw(s_drawType, &dp, sizeof dp)) {
        wgpuTextureViewRelease(dp.depth);
        return false;
    }
    noteDrawn();
    if (cw) noteCloudsDrawn();
    s_logPasses++;
    const auto now = std::chrono::steady_clock::now();
    if (s_logged && now >= s_nextLog && !ext::logFlag("fog_volume_stats")) {  // (after the first only with engine_scripts\log.json)
        s_nextLog = now + std::chrono::seconds(5);
        s_logPasses = 0;
    }
    if (!s_logged || now >= s_nextLog) {
        s_logged = true;
        s_nextLog = now + std::chrono::seconds(5);
        rt::lua::log("fog volume: %u x %u x %u, %u passes in 5 s, density %.6f (fog %s %.0f-%.0f), %u lights, shadows %s, far %.0f",
                     W, H, D, s_logPasses, double(u.fogCol[3]), env::typeText(fog.type), fog.start, fog.finish, count,
                     lb.shadows ? "on" : "off", double(farD));
        {  // the cloud layer: drawn, or why not
            const weather::Clouds wc = weather::clouds();
            if (cw)
                rt::lua::log("fog volume clouds: %u x %u, cover %.2f, base %.0f top %.0f, camera y %.0f, density %.2f detail %.2f motion %.2f",
                             cw, ch, weather::cloudCover(), wc.base, wc.top, double(cam[1]), vol.cloudDensity, vol.cloudDetail,
                             vol.cloudMotion);
            else
                rt::lua::log("fog volume clouds: none (%s; cover %.2f, base %.0f top %.0f, orbit look %.2f, camera y %.0f)",
                             !vol.clouds ? "clouds set to flat" : !gfxsettings::volumeClouds() ? "volume clouds off in graphics.json" : weather::cloudCover() <= 0.01 ? "no cloud cover"
                             : wc.top <= wc.base ? "top not over base" : "faded out by the orbit look",
                             weather::cloudCover(), wc.base, wc.top,
                             rt::terrain::planet().on ? double(rt::terrain::planet().orbitT) : 0.0, double(cam[1]));
        }
        s_logPasses = 0;
    }
    return true;
}

}  // namespace rt::gfx

// ---- Lua: env.volume / env.set_volume -------------------------------------------------------------------------------
namespace rt::fogvol {

void bindLua(sol::table& env);  // (environment.cpp declares it too)
void bindLua(sol::table& env) {
    // env.get_volume() -> { on, density, floor, falloff, noise, noise_size, glow, shafts, sky, lights, halo, halo_width,
    //                bolt_reach, point_reach, clear, engine_glow, engine_width, clouds,
    //                cloud_density, cloud_detail, cloud_motion, wind = {x, z},
    //                   running } (nil outside a custom level)
    env["get_volume"] = [](sol::this_state ts) -> sol::object {
        if (!levelRunning()) return sol::make_object(ts, sol::lua_nil);
        sol::state_view lua(ts);
        const Volume v = volume();
        sol::table t = lua.create_table();
        t["on"] = v.on;
        t["density"] = v.density;
        t["floor"] = v.floor;
        t["falloff"] = v.falloff;
        t["noise"] = v.noise;
        t["noise_size"] = v.noiseSize;
        t["glow"] = v.glow;
        t["shafts"] = v.shafts;
        t["sky"] = v.sky;
        t["lights"] = v.lights;
        t["halo"] = v.halo;
        t["halo_width"] = v.haloWidth;
        t["bolt_reach"] = v.boltReach;
        t["point_reach"] = v.pointReach;
        t["clear"] = v.clear;
        t["engine_glow"] = v.engineGlow;
        t["engine_width"] = v.engineWidth;
        t["clouds"] = v.clouds;
        t["cloud_density"] = v.cloudDensity;
        t["cloud_detail"] = v.cloudDetail;
        t["cloud_motion"] = v.cloudMotion;
        t["wind"] = lua.create_table_with("x", v.windX, "z", v.windZ);
        t["running"] = takesOver();
        return t;
    };
    // env.set_volume{ on, density, floor, falloff, noise, noise_size, glow, shafts, sky, lights, halo, halo_width,
    //                bolt_reach, point_reach, clear, engine_glow, engine_width, clouds,
    //                cloud_density, cloud_detail, cloud_motion, wind = {x, z} }
    // (any left out: as now), seconds to fade (default 0) -> ok, why
    env["set_volume"] = [](sol::table t, sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        Volume v = volume();
        if (sol::optional<bool> on = t["on"]) v.on = *on;
        const auto num = [&](const char* key, double& out) {
            if (sol::optional<double> x = t[key]) out = *x;
        };
        num("density", v.density);
        num("floor", v.floor);
        num("falloff", v.falloff);
        num("noise", v.noise);
        num("noise_size", v.noiseSize);
        num("glow", v.glow);
        num("shafts", v.shafts);
        num("sky", v.sky);
        num("lights", v.lights);
        num("halo", v.halo);
        num("halo_width", v.haloWidth);
        num("bolt_reach", v.boltReach);
        num("point_reach", v.pointReach);
        num("clear", v.clear);
        num("engine_glow", v.engineGlow);
        num("engine_width", v.engineWidth);
        if (sol::optional<bool> c = t["clouds"]) v.clouds = *c;
        num("cloud_density", v.cloudDensity);
        num("cloud_detail", v.cloudDetail);
    num("cloud_motion", v.cloudMotion);
        if (sol::optional<sol::table> w = t["wind"]) {
            if (sol::optional<double> x = (*w)["x"]) v.windX = *x;
            if (sol::optional<double> z = (*w)["z"]) v.windZ = *z;
        }
        const std::string why = setVolume(v, seconds.value_or(0));
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        rt::lua::log("env.set_volume: %s", why.c_str());
        return {false, sol::make_object(ts, why)};
    };
    // env.volume_reset(seconds): back to the defaults (the level fog as a plain volume)
    env["volume_reset"] = [](sol::optional<double> seconds, sol::this_state ts) -> std::tuple<bool, sol::object> {
        const std::string why = setVolume(Volume{}, seconds.value_or(0));
        if (why.empty()) return {true, sol::make_object(ts, sol::lua_nil)};
        return {false, sol::make_object(ts, why)};
    };
}

}  // namespace rt::fogvol
