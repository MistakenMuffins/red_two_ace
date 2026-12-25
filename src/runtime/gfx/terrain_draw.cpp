// Our own ground (terrain.h): an Aurora custom draw at the spot in the stream where the game would have drawn its
// heightmap tiles.
//
// The heights live in one R32Float texture (their baked sun shadow in an R8 one), the map's textures (terrain.h
// TerrainSurface) in a texture array (the layers), an R32Uint texture (per tile its MetaInfo word) and an RG8 atlas
// array (the masks), all uploaded on the render worker when a new map is built. The fragment shader blends a tile's layers by its mask as the game's TEV does
// (terrain.cpp, the textures). The map is drawn
// as 64-cell chunks, each a grid of quads at its own sample step (1-16, by distance) with a skirt ring around it that
// drops below the edge (hides the cracks where two steps meet). No vertex buffers: the vertex shader makes each
// vertex from vertex_index (quad, corner) and instance_index (the chunk). Cells split along the (1,0)-(0,1) diagonal,
// as the game's ground sampler (HeightTerrainSample? 0x7FCB34EC) splits them, so the surface is the one collisions
// use.
//
// It matches the game's own draws: the projection as Aurora hands it to its shaders (reversed Z, widescreen), the
// viewport depth range applied in the vertex shader, GX fog from the fragment depth, depth tested and written. This is
// the only file that reads Aurora's GX state (lib/gx/gx.hpp, which needs absl's headers: CMakeLists.txt).
#include "../terrain.h"
#include "gx_bridge.h"
#include "../lua_core.h"

#include <aurora/gfx.hpp>
#include <webgpu/webgpu_cpp.h>

#include "../../../extern/aurora/lib/gx/fifo.hpp"
#include "../../../extern/aurora/lib/gx/gx.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace rt::gfx {
namespace {

constexpr u32 kSteps = 7;  // 1, 2, 4, ... 64 (kTerrainMaxStep)

// The uniforms (WGSL struct U below)
struct Uniforms {
    float proj[16];      // rows: x, y, z, w (vec4 * mat in the shader)
    float view[12];      // world -> view, 3 rows
    float depthRange[4];  // the viewport's depth offset, scale, the far distance, fog strength (0 high up)
    float originCell[4];  // origin xyz, cell x
    float fog[4];         // cell z, fog a, fog b, fog c
    float fogColor[4];    // rgb, fog type
    float color[4];
    float ambient[4];
    float sunColor[4];    // rgb, w: 1 = has a sun
    float sunDir[4];      // towards the sun, view space
    float layerMtx[32][4];  // per layer 2 rows: model position -> uv
    u32 layerTex[16];       // per layer its texture layer
    float surface[4];       // x: 1 = textured, y: the cut-out layer (-1: none), z: the colour map's scale (0: none),
                            // w: 1 = the baked sun shadow on
    float outer[4];         // x: 1 = the ground past the map's edge, y: its mountains' height, z: the planet's radius
                            // (0: flat), w: the flat play area's radius (around the map's middle)
    // the near-ground extras (TevTerrainLight 0x7FD303AC)
    float detail[4];        // x: the detail texture's scale (0: none / off), y: 1 = the bump light is a point (view)
    float bumpT[4];         // the emboss shift: (light dir . bumpT, light dir . bumpB), view space
    float bumpB[4];
    float bumpLight[4];     // towards the light (direction), or the light's position (point)
    float morphStart[4];    // vertex alpha 0 = 1 - the LOD morph, per level (squared model distance; x scale)
    float morphScale[4];
    float morph[4];         // x: levels, y z: the eye in model units, w: 1 = the fade on (0: alpha 0 is 0; 2: on for
                            // the ripples only, the colour map in full near too: Look::patchesNear)
    float cloud[4];         // the cloud shadows' scale u, v and scroll u, v
    float cloudOn[4];       // x: 1 = on; y z w: the world's up in view space (the shader planet's fade)
    float planet[4];        // x: how opaque the ground is (1), y: the bent ground's night side darkness, z: the shader
                            // planet's fade (TerrainFrame::planetH; 0 none), w: the ground's alpha past the ball's edge
    float tint[4];          // rgb: the textures times this (Look::tint)
    // the water plane (TerrainFrame::water; vs_water / fs_water)
    float water[4];         // x: its height (world y), y: 1 = on (2: lava), z: how clear (0-1), w: the waves (0-3)
    float waterColor[4];    // rgb, w: the sun's glint on it
    float waterTime[4];     // x: seconds
};
static_assert(sizeof(Uniforms) == 1072);

struct Payload {
    aurora::gfx::Range uniforms;
    aurora::gfx::Range chunks;
    u32 first[kSteps];
    u32 count[kSteps];
    u64 version;
    u64 surfaceVersion;  // 0: none
    u32 water;           // the water plane is on (off: not drawn at all)
};
static_assert(sizeof(Payload) <= aurora::gfx::InlineDrawPayloadSize);

const char* const kShader = R"(
struct U {
    proj: mat4x4f,
    view0: vec4f, view1: vec4f, view2: vec4f,
    depth_range: vec4f,
    origin_cell: vec4f,
    fog: vec4f,
    fog_color: vec4f,
    color: vec4f,
    ambient: vec4f,
    sun_color: vec4f,
    sun_dir: vec4f,
    layer_mtx: array<vec4f, 32>,
    layer_tex: array<vec4u, 4>,
    surface: vec4f,
    outer: vec4f,
    detail: vec4f,
    bump_t: vec4f,
    bump_b: vec4f,
    bump_light: vec4f,
    morph_start: vec4f,
    morph_scale: vec4f,
    morph: vec4f,
    cloud: vec4f,
    cloud_on: vec4f,
    planet: vec4f,
    tint: vec4f,
    water: vec4f,
    water_color: vec4f,
    water_time: vec4f,
};
@group(0) @binding(0) var<uniform> u: U;
@group(0) @binding(1) var<storage, read> chunks: array<vec4u>;
@group(0) @binding(2) var heights: texture_2d<f32>;
@group(0) @binding(3) var layers: texture_2d_array<f32>;
@group(0) @binding(4) var tiles: texture_2d<u32>;
@group(0) @binding(5) var masks: texture_2d_array<f32>;
@group(0) @binding(6) var layer_samp: sampler;
@group(0) @binding(7) var mask_samp: sampler;
@group(0) @binding(8) var color_map: texture_2d<f32>;
@group(0) @binding(9) var shade: texture_2d<f32>;
@group(0) @binding(10) var detail_map: texture_2d<f32>;
@group(0) @binding(11) var cloud_map: texture_2d<f32>;

const kAtlas = 2048.0;
const kAtlasRow = 64u;  // masks along an atlas row

struct VOut {
    @builtin(position) pos: vec4f,
    @location(0) nrm: vec3f,
    @location(1) grid: vec2f,  // the sample (column, row)
    @location(2) mv: vec3f,    // view space position
    @location(3) up: vec3f,    // the planet's up here (away from its middle), view space
};

// Past the map's edge: value noise on world position (hashed lattice, quintic fade), ridged
fn hash2(p: vec2i) -> f32 {
    var h = (u32(p.x) * 0x8da6b343u) ^ (u32(p.y) * 0xd8163841u);
    h = (h ^ (h >> 16u)) * 0x7feb352du;
    h = (h ^ (h >> 15u)) * 0x846ca68bu;
    h = h ^ (h >> 16u);
    return f32(h & 0xffffffu) / 16777215.0;
}

fn vnoise(p: vec2f) -> f32 {
    let i = vec2i(floor(p));
    let f = p - floor(p);
    let w = f * f * f * (f * (f * 6.0 - 15.0) + 10.0);
    let a = hash2(i);
    let b = hash2(i + vec2i(1, 0));
    let c = hash2(i + vec2i(0, 1));
    let d = hash2(i + vec2i(1, 1));
    return mix(mix(a, b, w.x), mix(c, d, w.x), w.y);
}

// 0-1: ridges (1 - |2n - 1|, squared) over 5 octaves, the first about 6000 units across
fn mountains(xz: vec2f) -> f32 {
    var p = xz / 6000.0;
    var amp = 0.5;
    var sum = 0.0;
    var norm = 0.0;
    for (var o = 0; o < 5; o++) {
        let r = 1.0 - abs(2.0 * vnoise(p) - 1.0);
        sum = sum + r * r * amp;
        norm = norm + amp;
        amp = amp * 0.5;
        p = p * 2.03 + vec2f(17.3, 41.7);
    }
    return sum / norm;
}

fn height(p: vec2i) -> f32 {
    let dim = vec2i(textureDimensions(heights));
    let q = clamp(p, vec2i(0), dim - 1);
    let edge = textureLoad(heights, q, 0).r;
    if (u.outer.x < 0.5 || all(p == q)) {
        return edge;
    }
    // from the nearest edge height up into the mountains over the first 3000 units past the edge
    let cell = vec2f(u.origin_cell.w, u.fog.x);
    let away = length(vec2f(p - q) * cell);
    let world = vec2f(u.origin_cell.x, u.origin_cell.z) + vec2f(p) * cell;
    let t = smoothstep(0.0, 3000.0, away);
    return edge + mountains(world) * u.outer.y * t;
}

// The planet (outer.z its radius, 0: flat): inside the round play area (outer.w its radius, around the map's middle)
// the ground stays where it is; past it, a point at distance d bends around a sphere of that radius: its angle
// (d - play radius) / radius, its height above the map's base (origin y) kept along the sphere's normal. Returns the
// moved position and, in w, the angle (0 inside).
fn planet_centre() -> vec2f {
    let cell = vec2f(u.origin_cell.w, u.fog.x);
    let lo = vec2f(u.origin_cell.x, u.origin_cell.z);
    return lo + vec2f(textureDimensions(heights) - vec2u(1u)) * cell * 0.5;
}

fn bend(xz: vec2f, y: f32) -> vec4f {
    let R = u.outer.z;
    if (R <= 0.0) {
        return vec4f(xz.x, y, xz.y, 0.0);
    }
    let c = planet_centre();
    let v = xz - c;
    let d = length(v);
    let r0 = u.outer.w;
    if (d <= r0) {
        return vec4f(xz.x, y, xz.y, 0.0);
    }
    let dir = v / d;
    let th = min((d - r0) / R, 3.14159);
    let rad = R + y - u.origin_cell.y;
    let h = r0 + rad * sin(th);
    return vec4f(c.x + dir.x * h, u.origin_cell.y - R + rad * cos(th), c.y + dir.y * h, th);
}

@vertex
fn vs_main(@builtin(vertex_index) vi: u32, @builtin(instance_index) ii: u32) -> VOut {
    let ch = chunks[ii];
    let step = i32(ch.z);
    let n = 64u / ch.z;          // quads along a side
    let side = n + 2u;           // with the skirt ring
    let quad = vi / 6u;
    let k = vi % 6u;
    // two triangles a b c, b d c (a = 0,0  b = 1,0  c = 0,1  d = 1,1): the split along b-c
    let ox = select(0u, 1u, k == 1u || k == 3u || k == 4u);
    let oz = select(0u, 1u, k == 2u || k == 4u || k == 5u);
    let vx = quad % side + ox;
    let vz = quad / side + oz;
    let skirt = vx == 0u || vz == 0u || vx == n + 2u || vz == n + 2u;
    let g = vec2i(clamp(i32(vx) - 1, 0, i32(n)), clamp(i32(vz) - 1, 0, i32(n)));
    let dim = vec2i(textureDimensions(heights));
    var s = vec2i(bitcast<i32>(ch.x), bitcast<i32>(ch.y)) + g * step;
    if (u.outer.x < 0.5) {
        s = min(s, dim - 1);
    }
    var y = height(s);
    if (skirt) {
        y = y - bitcast<f32>(ch.w);
    }
    // the normal from the neighbours at this step
    let cell = vec2f(u.origin_cell.w, u.fog.x);
    let hl = height(s - vec2i(step, 0));
    let hr = height(s + vec2i(step, 0));
    let hd = height(s - vec2i(0, step));
    let hu = height(s + vec2i(0, step));
    let span = 2.0 * f32(step) * cell;
    var nw = normalize(vec3f((hl - hr) / span.x, 1.0, (hd - hu) / span.y));
    let wxz = vec2f(u.origin_cell.x + f32(s.x) * cell.x, u.origin_cell.z + f32(s.y) * cell.y);
    let bent = bend(wxz, y);
    var upw = vec3f(0.0, 1.0, 0.0);
    if (bent.w > 0.0) {
        // the normal turns with the sphere: rotate it in the plane of up and the way out from the middle
        let dir = normalize(wxz - planet_centre());
        upw = vec3f(dir.x * sin(bent.w), cos(bent.w), dir.y * sin(bent.w));
        let nd = dot(nw.xz, dir);
        let nd2 = nd * cos(bent.w) - nw.y * sin(bent.w);
        let ny2 = nd * sin(bent.w) + nw.y * cos(bent.w);
        nw = vec3f(nw.x + dir.x * (nd2 - nd), ny2, nw.z + dir.y * (nd2 - nd));
    }
    let world = vec4f(bent.xyz, 1.0);
    let mv = vec3f(dot(u.view0, world), dot(u.view1, world), dot(u.view2, world));
    var out: VOut;
    // past the far plane (the planet seen from space; depth_range.z the far distance): pulled in along its line of sight
    // into the last 0.1% before the far plane, still in distance order, so it is drawn where it would be on screen
    // instead of clipped (reversed Z: plenty of depth precision there)
    out.pos = to_clip(mv);
    out.nrm = vec3f(dot(u.view0.xyz, nw), dot(u.view1.xyz, nw), dot(u.view2.xyz, nw));
    out.grid = vec2f(s);
    out.up = vec3f(dot(u.view0.xyz, upw), dot(u.view1.xyz, upw), dot(u.view2.xyz, upw));
    out.mv = mv;
    return out;
}

// One layer at model position p (the game's: 16 units a cell), with its gradients
fn layer(l: u32, p: vec2f, dx: vec2f, dy: vec2f) -> vec4f {
    let r0 = u.layer_mtx[2u * l];
    let r1 = u.layer_mtx[2u * l + 1u];
    let uv = vec2f(r0.x * p.x + r0.z * p.y + r0.w, r1.x * p.x + r1.z * p.y + r1.w);
    let gx = vec2f(r0.x * dx.x + r0.z * dx.y, r1.x * dx.x + r1.z * dx.y);
    let gy = vec2f(r0.x * dy.x + r0.z * dy.y, r1.x * dy.x + r1.z * dy.y);
    let t = u.layer_tex[l / 4u][l % 4u];
    return textureSampleGrad(layers, layer_samp, uv, t, gx, gy);
}

// Past the map: its tiles mirrored at the edges (the layers' textures still run on unmirrored)
fn mirror(x: f32, w: f32) -> f32 {
    let m = abs(x) % (2.0 * w);
    return select(m, 2.0 * w - m, m > w);
}

// Vertex alpha 0 of the game's ground (HeightTerrainVtxMorph 0x7FCC23F0) is 1 - its LOD morph, which restarts at
// every LOD level: drawn per level on our ground that showed as rings around the camera. We use the finest level's
// band only, as one smooth fade: 1 near the camera (the ripples, no colour map), 0 past the band (the colour map, no
// ripples), by the true 3D distance from the eye (from high up the whole ground is "far"). The fade off: 0.
fn near_alpha(mv: vec3f) -> f32 {
    let k = u.morph_scale[0];
    if (u.morph.w < 0.5 || u.morph.x < 0.5 || k <= 0.0) {
        return 0.0;
    }
    let d = length(mv) * 16.0 / u.origin_cell.w;  // model units: 16 a cell
    return 1.0 - clamp(k * (d * d - u.morph_start[0]), 0.0, 1.0);
}

// The game's GX fog (its type, a b c, colour) from the fragment's depth, at the strength depth_range.w
fn fog_mix(col: vec3f, z: f32) -> vec3f {
    let ft = i32(u.fog_color.w);
    if (ft == 0) {
        return col;
    }
    let depth = 1.0 - z;
    var fb = 0.0;
    if ((ft & 8) != 0) {
        fb = u.fog.y * depth;
    } else {
        fb = u.fog.y / (u.fog.z - depth);
    }
    var f = clamp(fb - u.fog.w, 0.0, 1.0);
    var fz = f;
    let t = ft & 7;
    if (t == 4) {
        fz = 1.0 - exp2(-8.0 * f);
    } else if (t == 5) {
        fz = 1.0 - exp2(-8.0 * f * f);
    } else if (t == 6) {
        fz = exp2(-8.0 * (1.0 - f));
    } else if (t == 7) {
        f = 1.0 - f;
        fz = exp2(-8.0 * f * f);
    }
    return mix(col, u.fog_color.rgb, clamp(fz, 0.0, 1.0) * u.depth_range.w);
}

// view space -> clip, as the ground's vertices: past the far plane pulled in just inside it (in distance order),
// the viewport's depth range applied
fn to_clip(mv: vec3f) -> vec4f {
    let far = max(u.depth_range.z, 100.0);
    let dist = -mv.z;
    var mvp = mv;
    if (dist > far * 0.999) {
        let pulled = far * (0.999 + 0.0009 * (1.0 - far * 0.999 / dist));
        mvp = mv * (pulled / dist);
    }
    var pos = vec4f(mvp, 1.0) * u.proj;
    if (pos.z >= 0.0 && pos.z <= pos.w) {
        pos.z = clamp(pos.w * u.depth_range.x + pos.z * u.depth_range.y, 0.0, pos.w);
    }
    return pos;
}

fn ground(at: vec2f, a0: f32) -> vec3f {
    let p = at * 16.0;
    let dx = dpdx(p);
    let dy = dpdy(p);
    let tdim = vec2i(textureDimensions(tiles));
    let span = vec2f(tdim) * 8.0;
    let inside = all(at >= vec2f(0.0)) && all(at <= span);
    let grid = vec2f(mirror(at.x, span.x), mirror(at.y, span.y));
    let tile = clamp(vec2i(floor(grid / 8.0)), vec2i(0), tdim - 1);
    let info = textureLoad(tiles, tile, 0).r;
    let count = info & 3u;
    let l = min(vec3u((info >> 4u) & 15u, (info >> 8u) & 15u, (info >> 12u) & 15u), vec3u(15u));
    let c0 = layer(l.x, p, dx, dy).rgb;
    let c1 = layer(l.y, p, dx, dy).rgb;
    let c2 = layer(l.z, p, dx, dy).rgb;
    // the mask: texel centres on the tile's corners
    let idx = info >> 16u;
    let per = kAtlasRow * kAtlasRow;
    let slot = idx % per;
    let local = clamp(grid - vec2f(tile) * 8.0, vec2f(0.0), vec2f(8.0));
    let texel = vec2f(f32(slot % kAtlasRow), f32(slot / kAtlasRow)) * 32.0 + local * (31.0 / 8.0) + 0.5;
    let m = textureSampleLevel(masks, mask_samp, texel / kAtlas, i32(idx / per), 0.0).rg;
    var w = vec3f(1.0, 0.0, 0.0);
    if (count == 2u) {
        w = vec3f(m.r, 1.0 - m.g, 0.0);
        // the cut-out layer: a hole where it wins (the game's alpha test at 0x80)
        let cut = i32(u.surface.y);
        if (inside && cut >= 0 && ((i32(l.x) == cut && 1.0 - m.g <= 0.5) || (i32(l.y) == cut && m.g <= 0.5))) {
            discard;
        }
    } else if (count == 3u) {
        w = vec3f(m.r, m.g, clamp(1.0 - m.r - m.g, 0.0, 1.0));
    }
    var col = c0 * w.x + c1 * w.y + c2 * w.z;
    // the colour map over the whole ground (the game's TevTerrainColorMap)
    let cs = u.surface.z;
    let cm = textureSampleGrad(color_map, layer_samp, p * cs, dx * cs, dy * cs).rgb;
    if (cs > 0.0) {
        col = col * mix(cm, vec3f(1.0), a0);
    }
    return col;
}

fn ground_color(in: VOut) -> vec4f {
    var base = u.color.rgb;
    let p = in.grid * 16.0;
    let a0 = near_alpha(in.mv);
    let tex = ground(in.grid, select(a0, 0.0, u.morph.w > 1.5));  // (morph.w 2: the colour map's patches near too)
    if (u.surface.x > 0.5) {
        base = tex * u.tint.rgb;
    }
    let n = normalize(in.nrm);
    var light = u.ambient.rgb;
    if (u.sun_color.w > 0.5) {
        // the game's baked sun shadow (shadow_0), filtered between samples
        var lit = 1.0;
        let sdim = vec2f(textureDimensions(shade));
        if (u.surface.w > 0.5 && all(in.grid >= vec2f(0.0)) && all(in.grid <= sdim - 1.0)) {
            lit = textureSampleLevel(shade, mask_samp, (in.grid + 0.5) / vec2f(textureDimensions(shade)), 0.0).r;
        }
        // the cloud shadows (TevTerrainCloudLight 0x7FD30590): the sun term x (1 - cloud)
        var cloud = 0.0;
        if (u.cloud_on.x > 0.5) {
            let cuv = vec2f(p.x * u.cloud.x + u.cloud.z, p.y * u.cloud.y + u.cloud.w);
            cloud = textureSampleGrad(cloud_map, layer_samp, cuv, dpdx(p) * u.cloud.xy, dpdy(p) * u.cloud.xy).r;
        }
        light = light + u.sun_color.rgb * max(dot(n, u.sun_dir.xyz), 0.0) * lit * (1.0 - cloud);
    }
    light = min(light, vec3f(1.0));
    // the sand ripples (TevTerrainDetail 0x7FD30644): an emboss bump of the detail texture T, its second sample
    // shifted towards the bump light along the game's tangent / binormal; three TEV stages:
    // r = L (1 + T); r = clamp(r - T' L, 0, 1); L = mix(L, r, a0)
    let ds = u.detail.x;
    let duv = p * ds;
    let dgx = dpdx(p) * ds;
    let dgy = dpdy(p) * ds;
    let t0 = textureSampleGrad(detail_map, layer_samp, duv, dgx, dgy).r;
    var ldir = u.bump_light.xyz;
    if (u.detail.y > 0.5) {
        ldir = u.bump_light.xyz - in.mv;
    }
    ldir = normalize(ldir);
    let shift = vec2f(dot(ldir, u.bump_t.xyz), dot(ldir, u.bump_b.xyz));
    let t1 = textureSampleGrad(detail_map, layer_samp, duv + shift, dgx, dgy).r;
    if (ds > 0.0) {
        let r = clamp(light * (1.0 + t0) - t1 * light, vec3f(0.0), vec3f(1.0));
        light = mix(light, r, a0);
    }
    var col = base * light;
    // the planet's night side: dark where the sun is under the local horizon (the round part's up turns away from it)
    let up = normalize(in.up);
    let sun_up = dot(up, u.sun_dir.xyz);
    if (u.planet.y > 0.0 && u.sun_color.w > 0.5) {
        col = col * mix(1.0 - u.planet.y, 1.0, smoothstep(-0.25, 0.2, sun_up));
    }
    col = fog_mix(col, in.pos.z);
    // the shader planet's fade: past the ball's edge (the eye's ray misses it) the ground fades out (the planet's
    // own pass covers it where the ray meets the ball)
    var alpha = u.planet.x;
    if (u.planet.z > 0.0) {
        let h = u.planet.z;
        let dy = dot(normalize(in.mv), u.cloud_on.yzw);
        let b = (1.0 + h) * dy;
        let disc = b * b - (2.0 * h + h * h);
        let meets = smoothstep(-0.002 * h, 0.002 * h, disc) * select(0.0, 1.0, b < 0.0);
        alpha = mix(u.planet.w, 1.0, meets);
    }
    return vec4f(col, alpha);
}

// ---- the water plane (2026-12-09): a grid round the eye at the water's height out to the far distance, finer
// near the eye, bent with the ground past the play area; the ground in front of it (higher) hides it by depth ----
const kWaterGrid = 96u;  // quads along a side

struct WOut {
    @builtin(position) pos: vec4f,
    @location(0) world: vec2f,  // world x, z
    @location(1) mv: vec3f,
};

@vertex
fn vs_water(@builtin(vertex_index) vi: u32) -> WOut {
    var out: WOut;
    out.pos = vec4f(0.0, 0.0, -2.0, 1.0);  // (off: outside the clip space, nothing drawn)
    out.world = vec2f(0.0);
    out.mv = vec3f(0.0);
    if (u.water.y < 0.5) {
        return out;
    }
    let quad = vi / 6u;
    let k = vi % 6u;
    let ox = select(0u, 1u, k == 1u || k == 3u || k == 4u);
    let oz = select(0u, 1u, k == 2u || k == 4u || k == 5u);
    let g = vec2f(f32(quad % kWaterGrid + ox), f32(quad / kWaterGrid + oz)) / f32(kWaterGrid) * 2.0 - 1.0;
    let far = max(u.depth_range.z, 100.0);
    let eye = -(u.view0.xyz * u.view0.w + u.view1.xyz * u.view1.w + u.view2.xyz * u.view2.w);
    let xz = eye.xz + sign(g) * g * g * far;
    let bent = bend(xz, u.water.x);
    let world = vec4f(bent.xyz, 1.0);
    let mv = vec3f(dot(u.view0, world), dot(u.view1, world), dot(u.view2, world));
    out.pos = to_clip(mv);
    out.world = xz;
    out.mv = mv;
    return out;
}

// The ground's height under a world x, z (before the planet bend), as the full-detail mesh makes it: the four samples
// round it, split along b-c like vs_main's quads (a b c, b d c). For the shore's fade (fs_water)
fn ground_at(xz: vec2f) -> f32 {
    let cell = vec2f(u.origin_cell.w, u.fog.x);
    let g = (xz - vec2f(u.origin_cell.x, u.origin_cell.z)) / cell;
    let i = vec2i(floor(g));
    let f = g - floor(g);
    let a = height(i);
    let b = height(i + vec2i(1, 0));
    let c = height(i + vec2i(0, 1));
    let d = height(i + vec2i(1, 1));
    if (f.x + f.y <= 1.0) {
        return a + (b - a) * f.x + (c - a) * f.y;
    }
    return d + (c - d) * (1.0 - f.x) + (b - d) * (1.0 - f.y);
}

// how deep the water gets over the shore's fade (world units): clear at the waterline, as set at this depth
const kShoreFade = 10.0;

// the ripples' height field (two drifting octaves of value noise), world x, z
fn wave_h(p: vec2f) -> f32 {
    let t = u.water_time.x * u.water.w;
    return vnoise(p * 0.02 + vec2f(t * 0.05, t * 0.03)) + 0.5 * vnoise(p * 0.055 - vec2f(t * 0.04, -t * 0.06));
}

// Lava (2026-12-16, terrain.set_look water_style "lava"): a dark crust drifting over glowing cracks, lit by its own
// heat (no sun, no sky in it), opaque; water_color is the hot colour, the waves its flow speed
fn fs_lava(in: WOut) -> vec4f {
    let p = in.world;
    let t = u.water_time.x * u.water.w;
    let q = p * 0.0035 + vec2f(t * 0.012, t * 0.008);
    let warp = vec2f(vnoise(q * 1.7 + vec2f(3.1, 7.7)), vnoise(q * 1.7 - vec2f(5.3, 1.9))) - 0.5;
    let f = 0.62 * vnoise(q + warp * 0.8) + 0.38 * vnoise(q * 2.9 - vec2f(t * 0.02, -t * 0.015) + warp);
    // the cracks: where the crust pattern crosses its middle, wider and brighter where the big swell runs hot
    let swell = vnoise(p * 0.0007 + vec2f(-t * 0.004, t * 0.003));
    let crack = 1.0 - smoothstep(0.0, 0.035 + 0.05 * swell, abs(f - 0.5));
    let pulse = 0.85 + 0.15 * sin(u.water_time.x * 1.3 + swell * 6.283);
    let hot = u.water_color.rgb;
    let crust = hot * 0.16 + vec3f(0.035, 0.02, 0.015);
    var col = mix(crust * (0.7 + 0.6 * swell), hot * 1.5 + vec3f(0.25, 0.2, 0.05) * swell, crack * pulse);
    // the shore: the edge glows (the crust is thinnest there) and the lava fades into the ground over the last few units
    let depth = u.water.x - ground_at(p);
    let edge = 1.0 - smoothstep(0.0, kShoreFade * 1.5, depth);
    col = mix(col, hot * 1.3, edge * 0.6);
    col = fog_mix(col, in.pos.z);
    return vec4f(col, smoothstep(0.0, kShoreFade * 0.4, depth));
}

@fragment
fn fs_water(in: WOut) -> @location(0) vec4f {
    if (u.water.y > 1.5) {
        return fs_lava(in);
    }
    let p = in.world;
    let e = 2.0;
    let h0 = wave_h(p);
    let amp = 6.0 * u.water.w;
    let nw = normalize(vec3f(-(wave_h(p + vec2f(e, 0.0)) - h0) / e * amp, 1.0, -(wave_h(p + vec2f(0.0, e)) - h0) / e * amp));
    let n = normalize(vec3f(dot(u.view0.xyz, nw), dot(u.view1.xyz, nw), dot(u.view2.xyz, nw)));
    let v = normalize(-in.mv);
    var light = u.ambient.rgb;
    var spec = 0.0;
    if (u.sun_color.w > 0.5) {
        light = light + u.sun_color.rgb * max(dot(n, u.sun_dir.xyz), 0.0) * 0.6;
        spec = pow(max(dot(reflect(-u.sun_dir.xyz, n), v), 0.0), 90.0) * u.water_color.w * 1.5;
    }
    let fres = pow(1.0 - clamp(dot(n, v), 0.0, 1.0), 4.0);
    var col = u.water_color.rgb * min(light, vec3f(1.0));
    // the sky in it (W4, 2026-12-10): the reflected ray's sky, the horizon's colour (the fog's) up to a deeper,
    // bluer zenith, by fresnel: a little looking straight down, nearly all of it at low angles
    let up_v = vec3f(u.view0.y, u.view1.y, u.view2.y);  // (the world's up in view space)
    let r = reflect(-v, n);
    let sky = mix(u.fog_color.rgb * 1.05, u.fog_color.rgb * vec3f(0.55, 0.68, 0.95), smoothstep(0.0, 0.6, dot(r, up_v)));
    col = mix(col, sky, mix(0.08, 0.9, fres));
    col = col + u.sun_color.rgb * spec;
    // the shore (2026-12-10: the water cut the beach's cells into blocks): over shallow ground the water fades
    // out towards the waterline, with a little foam, so the edge follows the ground smoothly and never fights it
    let depth = u.water.x - ground_at(p);
    let shore = smoothstep(0.0, kShoreFade, depth);
    let foam = (1.0 - smoothstep(0.0, kShoreFade * 0.6, depth)) * (0.6 + 0.4 * h0 / 1.5) * 0.35;
    col = mix(col, max(min(light, vec3f(1.0)), vec3f(0.6)), clamp(foam, 0.0, 1.0));
    col = fog_mix(col, in.pos.z);
    // clear: the ground under it shows through looking down; opaque at low angles and in the glint
    let alpha = clamp(mix(1.0 - u.water.z, 1.0, max(fres, spec)), 0.0, 1.0) * shore;
    return vec4f(col, alpha);
}
)";

aurora::gfx::DrawTypeId s_type = aurora::gfx::InvalidDrawType;

// the newest heights and textures, for the render worker to upload
std::mutex s_latestLock;
std::shared_ptr<const TerrainHeights> s_latest;
std::shared_ptr<const TerrainSurface> s_latestSurface;

// ---- render worker ------------------------------------------------------------------------------------------------
struct Pipe {
    wgpu::RenderPipeline pipeline;
    wgpu::RenderPipeline water;  // the water plane: the same bindings, vs_water / fs_water
    wgpu::BindGroupLayout bgl;
};
struct Tex {
    wgpu::Texture texture;
    wgpu::TextureView view;
    u64 version = 0;
};
Tex s_heights, s_shade;
struct Surface {
    Tex layers, tiles, masks, color, detail, cloud;
    u64 version = 0;
    u64 baseVersion = 0;  // TerrainSurface::baseVersion of the textures uploaded (0: none to share)
    u32 maskLayers = 0, tilesX = 0, tilesZ = 0;
};
Surface s_surface;  // version 0: the stand-ins (1 x 1)
wgpu::Sampler s_layerSamp, s_maskSamp;

Tex makeTexture(const aurora::gfx::DrawContext& ctx, const char* label, wgpu::TextureFormat fmt, u32 w, u32 h, u32 layers,
                u32 mips, bool array) {
    Tex t;
    const wgpu::TextureDescriptor td{
        .label = label,
        .usage = wgpu::TextureUsage::TextureBinding | wgpu::TextureUsage::CopyDst,
        .dimension = wgpu::TextureDimension::e2D,
        .size = {w, h, layers},
        .format = fmt,
        .mipLevelCount = mips,
    };
    t.texture = ctx.device.CreateTexture(&td);
    const wgpu::TextureViewDescriptor vd{
        .dimension = array ? wgpu::TextureViewDimension::e2DArray : wgpu::TextureViewDimension::e2D};
    t.view = t.texture.CreateView(&vd);
    return t;
}

void write(const aurora::gfx::DrawContext& ctx, const Tex& t, u32 mip, u32 layer, u32 w, u32 h, u32 texelBytes,
           const void* data) {
    const wgpu::TexelCopyTextureInfo dst{.texture = t.texture, .mipLevel = mip, .origin = {0, 0, layer}};
    const wgpu::TexelCopyBufferLayout layout{.bytesPerRow = w * texelBytes, .rowsPerImage = h};
    const wgpu::Extent3D size{w, h, 1};
    ctx.queue.WriteTexture(&dst, data, size_t(w) * h * texelBytes, &layout, &size);
}

bool uploadHeights(const aurora::gfx::DrawContext& ctx, u64 version) {
    if (s_heights.version == version && s_heights.view) return true;
    std::shared_ptr<const TerrainHeights> h;
    {
        std::lock_guard lock(s_latestLock);
        h = s_latest;
    }
    if (!h || h->version != version || !h->w || !h->h || h->y.size() != size_t(h->w) * h->h) return false;
    s_heights = makeTexture(ctx, "terrain heights", wgpu::TextureFormat::R32Float, h->w, h->h, 1, 1, false);
    write(ctx, s_heights, 0, 0, h->w, h->h, 4, h->y.data());
    s_heights.version = version;
    if (h->shade.size() == size_t(h->w) * h->h) {
        s_shade = makeTexture(ctx, "terrain shade", wgpu::TextureFormat::R8Unorm, h->w, h->h, 1, 1, false);
        write(ctx, s_shade, 0, 0, h->w, h->h, 1, h->shade.data());
    } else {
        const u8 lit = 255;
        s_shade = makeTexture(ctx, "terrain shade", wgpu::TextureFormat::R8Unorm, 1, 1, 1, 1, false);
        write(ctx, s_shade, 0, 0, 1, 1, 1, &lit);
    }
    return true;
}

// A 1 x 1 RGBA8 texture of one colour
Tex single(const aurora::gfx::DrawContext& ctx, const char* label, u32 rgba) {
    Tex t = makeTexture(ctx, label, wgpu::TextureFormat::RGBA8Unorm, 1, 1, 1, 1, false);
    write(ctx, t, 0, 0, 1, 1, 4, &rgba);
    return t;
}

// An RGBA8 texture from its mips (level 0 first, as terrain.cpp appendMips lays them out)
Tex withMips(const aurora::gfx::DrawContext& ctx, const char* label, u32 w, u32 h, u32 mips, const std::vector<u8>& texels) {
    Tex t = makeTexture(ctx, label, wgpu::TextureFormat::RGBA8Unorm, w, h, 1, mips, false);
    const u8* c = texels.data();
    for (u32 m = 0; m < mips; m++) {
        write(ctx, t, m, 0, w, h, 4, c);
        c += size_t(w) * h * 4;
        w = std::max(1u, w / 2), h = std::max(1u, h / 2);
    }
    return t;
}

// The textures for this version, or 1 x 1 stand-ins (version 0, or not handed over yet: the plain colour)
void uploadSurface(const aurora::gfx::DrawContext& ctx, u64 version) {
    if (!s_layerSamp) {
        const wgpu::SamplerDescriptor ls{.label = "terrain layers",
                                         .addressModeU = wgpu::AddressMode::Repeat,
                                         .addressModeV = wgpu::AddressMode::Repeat,
                                         .magFilter = wgpu::FilterMode::Linear,
                                         .minFilter = wgpu::FilterMode::Linear,
                                         .mipmapFilter = wgpu::MipmapFilterMode::Linear,
                                         .maxAnisotropy = 4};
        s_layerSamp = ctx.device.CreateSampler(&ls);
        const wgpu::SamplerDescriptor ms{.label = "terrain masks",
                                         .magFilter = wgpu::FilterMode::Linear,
                                         .minFilter = wgpu::FilterMode::Linear};
        s_maskSamp = ctx.device.CreateSampler(&ms);
    }
    if (s_surface.layers.view && s_surface.version == version) return;
    std::shared_ptr<const TerrainSurface> sf;
    if (version) {
        std::lock_guard lock(s_latestLock);
        if (s_latestSurface && s_latestSurface->version == version) sf = s_latestSurface;
    }
    if (!sf) {
        if (s_surface.layers.view && s_surface.version == 0) return;
        const u32 grey = 0xFF808080u, none = 0;
        const u16 noMask = 0;
        s_surface.layers = makeTexture(ctx, "terrain layers", wgpu::TextureFormat::RGBA8Unorm, 1, 1, 1, 1, true);
        write(ctx, s_surface.layers, 0, 0, 1, 1, 4, &grey);
        s_surface.tiles = makeTexture(ctx, "terrain tiles", wgpu::TextureFormat::R32Uint, 1, 1, 1, 1, false);
        write(ctx, s_surface.tiles, 0, 0, 1, 1, 4, &none);
        s_surface.masks = makeTexture(ctx, "terrain masks", wgpu::TextureFormat::RG8Unorm, 1, 1, 1, 1, true);
        write(ctx, s_surface.masks, 0, 0, 1, 1, 2, &noMask);
        const u32 white = 0xFFFFFFFFu;
        s_surface.color = makeTexture(ctx, "terrain colour map", wgpu::TextureFormat::RGBA8Unorm, 1, 1, 1, 1, false);
        write(ctx, s_surface.color, 0, 0, 1, 1, 4, &white);
        s_surface.detail = single(ctx, "terrain detail", 0);
        s_surface.cloud = single(ctx, "terrain clouds", 0);
        s_surface.version = 0;
        s_surface.baseVersion = 0;
        return;
    }
    // the level's own texture paint (terrain.cpp dressFull): same textures, only the tiles and our masks go up again
    if (sf->baseVersion && s_surface.baseVersion == sf->baseVersion && s_surface.layers.view &&
        s_surface.maskLayers == std::max(1u, sf->maskLayers) && s_surface.tilesX == sf->tilesX && s_surface.tilesZ == sf->tilesZ &&
        sf->maskTexels.size() >= size_t(sf->maskLayers) * kTerrainMaskAtlas * kTerrainMaskAtlas * 2) {
        write(ctx, s_surface.tiles, 0, 0, sf->tilesX, sf->tilesZ, 4, sf->tiles.data());
        for (u32 l = sf->maskKeep; l < sf->maskLayers; l++)
            write(ctx, s_surface.masks, 0, l, kTerrainMaskAtlas, kTerrainMaskAtlas, 2,
                  sf->maskTexels.data() + size_t(l) * kTerrainMaskAtlas * kTerrainMaskAtlas * 2);
        s_surface.version = version;
        return;
    }
    s_surface.layers = makeTexture(ctx, "terrain layers", wgpu::TextureFormat::RGBA8Unorm, sf->texW, sf->texH,
                                   sf->texLayers, sf->texMips, true);
    const u8* src = sf->texels.data();
    for (u32 l = 0; l < sf->texLayers; l++) {
        u32 w = sf->texW, h = sf->texH;
        for (u32 m = 0; m < sf->texMips; m++) {
            write(ctx, s_surface.layers, m, l, w, h, 4, src);
            src += size_t(w) * h * 4;
            w = std::max(1u, w / 2), h = std::max(1u, h / 2);
        }
    }
    s_surface.tiles = makeTexture(ctx, "terrain tiles", wgpu::TextureFormat::R32Uint, sf->tilesX, sf->tilesZ, 1, 1, false);
    write(ctx, s_surface.tiles, 0, 0, sf->tilesX, sf->tilesZ, 4, sf->tiles.data());
    const u32 maskLayers = std::max(1u, sf->maskLayers);
    s_surface.masks = makeTexture(ctx, "terrain masks", wgpu::TextureFormat::RG8Unorm, kTerrainMaskAtlas,
                                  kTerrainMaskAtlas, maskLayers, 1, true);
    for (u32 l = 0; l < sf->maskLayers; l++)
        write(ctx, s_surface.masks, 0, l, kTerrainMaskAtlas, kTerrainMaskAtlas, 2,
              sf->maskTexels.data() + size_t(l) * kTerrainMaskAtlas * kTerrainMaskAtlas * 2);
    if (sf->colorW && sf->colorH) {
        s_surface.color = makeTexture(ctx, "terrain colour map", wgpu::TextureFormat::RGBA8Unorm, sf->colorW, sf->colorH,
                                      1, sf->colorMips, false);
        const u8* c = sf->colorTexels.data();
        u32 w = sf->colorW, h = sf->colorH;
        for (u32 m = 0; m < sf->colorMips; m++) {
            write(ctx, s_surface.color, m, 0, w, h, 4, c);
            c += size_t(w) * h * 4;
            w = std::max(1u, w / 2), h = std::max(1u, h / 2);
        }
    } else {
        const u32 white = 0xFFFFFFFFu;
        s_surface.color = makeTexture(ctx, "terrain colour map", wgpu::TextureFormat::RGBA8Unorm, 1, 1, 1, 1, false);
        write(ctx, s_surface.color, 0, 0, 1, 1, 4, &white);
    }
    s_surface.detail = sf->detailW ? withMips(ctx, "terrain detail", sf->detailW, sf->detailH, sf->detailMips,
                                               sf->detailTexels)
                                   : single(ctx, "terrain detail", 0);
    s_surface.cloud = sf->cloudW ? withMips(ctx, "terrain clouds", sf->cloudW, sf->cloudH, sf->cloudMips, sf->cloudTexels)
                                 : single(ctx, "terrain clouds", 0);
    s_surface.version = version;
    s_surface.baseVersion = sf->baseVersion;
    s_surface.maskLayers = maskLayers, s_surface.tilesX = sf->tilesX, s_surface.tilesZ = sf->tilesZ;
}

void draw(const aurora::gfx::DrawContext& ctx, const wgpu::RenderPassEncoder& pass, const void* payload, size_t size,
          void*) {
    if (size != sizeof(Payload)) return;
    Payload p;
    memcpy(&p, payload, sizeof p);
    const auto& layout = ctx.layout;
    if (!layout.colorAttachmentCount || !uploadHeights(ctx, p.version)) return;
    uploadSurface(ctx, p.surfaceVersion);
    static std::unordered_map<u64, Pipe> pipes;
    Pipe& pp = pipes[layout.key];
    if (!pp.pipeline) {
        wgpu::ShaderSourceWGSL wgsl{};
        // the fragment entry: colour only, or colour and the ground's view space normal into Aurora's normal target
        // (as GX's depth-writing draws do). Without it the lighting engine took the ground's normal from the depth,
        // and the depth bias (below: a different amount on each triangle) gave every triangle its own: laser lights
        // on the ground showed a checkerboard (2026-12-14). Its location: the layout's normal attachment
        u32 normalAt = 0;
        for (u32 i = 0; i < layout.colorAttachmentCount; i++)
            if (layout.colorAttachments[i].semantic == aurora::gfx::ColorAttachmentSemantic::Normal) normalAt = i;
        std::string code = kShader;
        if (normalAt) {
            code += "struct GroundOut {\n    @location(0) color: vec4f,\n    @location(" + std::to_string(normalAt) +
                    ") normal: vec4f,\n};\n@fragment\nfn fs_main(in: VOut) -> GroundOut {\n    var o: GroundOut;\n"
                    "    o.color = ground_color(in);\n    o.normal = vec4f(normalize(in.nrm) * 0.5 + 0.5, 1.0);\n"
                    "    return o;\n}\n";
        } else {
            code += "@fragment\nfn fs_main(in: VOut) -> @location(0) vec4f { return ground_color(in); }\n";
        }
        wgsl.code = code.c_str();
        const wgpu::ShaderModuleDescriptor md{.nextInChain = &wgsl, .label = "terrain"};
        const wgpu::ShaderModule module = ctx.device.CreateShaderModule(&md);
        const auto frag = wgpu::ShaderStage::Fragment;
        const wgpu::BindGroupLayoutEntry entries[12] = {
            {.binding = 0,
             .visibility = wgpu::ShaderStage::Vertex | frag,
             .buffer = {.type = wgpu::BufferBindingType::Uniform, .minBindingSize = sizeof(Uniforms)}},
            {.binding = 1,
             .visibility = wgpu::ShaderStage::Vertex,
             .buffer = {.type = wgpu::BufferBindingType::ReadOnlyStorage, .minBindingSize = 16}},
            {.binding = 2,  // (the fragment stage too: the water's shore fade, fs_water ground_at)
             .visibility = wgpu::ShaderStage::Vertex | wgpu::ShaderStage::Fragment,
             .texture = {.sampleType = wgpu::TextureSampleType::UnfilterableFloat,
                         .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 3,
             .visibility = frag,
             .texture = {.sampleType = wgpu::TextureSampleType::Float,
                         .viewDimension = wgpu::TextureViewDimension::e2DArray}},
            {.binding = 4,
             .visibility = frag,
             .texture = {.sampleType = wgpu::TextureSampleType::Uint, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 5,
             .visibility = frag,
             .texture = {.sampleType = wgpu::TextureSampleType::Float,
                         .viewDimension = wgpu::TextureViewDimension::e2DArray}},
            {.binding = 6, .visibility = frag, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
            {.binding = 7, .visibility = frag, .sampler = {.type = wgpu::SamplerBindingType::Filtering}},
            {.binding = 8,
             .visibility = frag,
             .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 9,
             .visibility = frag,
             .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 10,
             .visibility = frag,
             .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
            {.binding = 11,
             .visibility = frag,
             .texture = {.sampleType = wgpu::TextureSampleType::Float, .viewDimension = wgpu::TextureViewDimension::e2D}},
        };
        const wgpu::BindGroupLayoutDescriptor bd{.label = "terrain", .entryCount = 12, .entries = entries};
        pp.bgl = ctx.device.CreateBindGroupLayout(&bd);
        const wgpu::PipelineLayoutDescriptor pld{.label = "terrain", .bindGroupLayoutCount = 1, .bindGroupLayouts = &pp.bgl};
        const wgpu::PipelineLayout pl = ctx.device.CreatePipelineLayout(&pld);
        // blended by the fragment's alpha (1 = opaque as ever; less while fading out over the shader planet)
        const wgpu::BlendState over{
            .color = {.operation = wgpu::BlendOperation::Add,
                      .srcFactor = wgpu::BlendFactor::SrcAlpha,
                      .dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha},
            .alpha = {.operation = wgpu::BlendOperation::Add,
                      .srcFactor = wgpu::BlendFactor::One,
                      .dstFactor = wgpu::BlendFactor::OneMinusSrcAlpha}};
        std::array<wgpu::ColorTargetState, aurora::gfx::MaxColorAttachments> targets{};
        for (u32 i = 0; i < layout.colorAttachmentCount; i++) {
            const bool scene = i == aurora::gfx::SceneColorAttachmentIndex;
            targets[i] = {.format = layout.colorAttachments[i].format,
                          .blend = scene ? &over : nullptr,
                          .writeMask = scene || (normalAt && i == normalAt) ? wgpu::ColorWriteMask::All
                                                                            : wgpu::ColorWriteMask::None};
        }
        const wgpu::FragmentState fs{
            .module = module, .entryPoint = "fs_main", .targetCount = layout.colorAttachmentCount, .targets = targets.data()};
        // the ground a little further from the eye than its true depth: the game lays its burn marks (BurnMarkDrawQuad?,
        // flat quads on the ground's tangent plane at their centres), footprints and decals exactly on the same heights,
        // drawn through GX, and the two pipelines' depths for one surface differ in the last bits. The marks flickered
        // through the ground and stood in layers where several overlapped (2026-12-14). Reversed z: smaller = further
        const float away = aurora::gfx::uses_reversed_z() ? -1.f : 1.f;
        const wgpu::DepthStencilState ds{
            .format = layout.depthStencilFormat,
            .depthWriteEnabled = true,
            .depthCompare = aurora::gfx::uses_reversed_z() ? wgpu::CompareFunction::GreaterEqual
                                                           : wgpu::CompareFunction::LessEqual,
            .depthBias = static_cast<int32_t>(away * 2048),
            .depthBiasSlopeScale = away * 2.f};
        const wgpu::RenderPipelineDescriptor rd{
            .label = "terrain",
            .layout = pl,
            .vertex = {.module = module, .entryPoint = "vs_main"},
            .primitive = {.topology = wgpu::PrimitiveTopology::TriangleList, .cullMode = wgpu::CullMode::None},
            .depthStencil = layout.depthStencilFormat != wgpu::TextureFormat::Undefined ? &ds : nullptr,
            .multisample = {.count = layout.sampleCount},
            .fragment = &fs,
        };
        pp.pipeline = ctx.device.CreateRenderPipeline(&rd);
        // the water: blended over the ground by its alpha, depth tested and written (what is under it, drawn later,
        // stays under it)
        // (colour only: the normal target keeps the ground's under it)
        auto wtargets = targets;
        if (normalAt) wtargets[normalAt].writeMask = wgpu::ColorWriteMask::None;
        const wgpu::FragmentState wfs{
            .module = module, .entryPoint = "fs_water", .targetCount = layout.colorAttachmentCount, .targets = wtargets.data()};
        wgpu::RenderPipelineDescriptor wd = rd;
        wd.label = "terrain water";
        wd.vertex = {.module = module, .entryPoint = "vs_water"};
        wd.fragment = &wfs;
        pp.water = ctx.device.CreateRenderPipeline(&wd);
    }
    const wgpu::BindGroupEntry bge[12] = {
        {.binding = 0, .buffer = ctx.uniformBuffer, .offset = p.uniforms.offset, .size = sizeof(Uniforms)},
        {.binding = 1, .buffer = ctx.storageBuffer, .offset = p.chunks.offset, .size = p.chunks.size},
        {.binding = 2, .textureView = s_heights.view},
        {.binding = 3, .textureView = s_surface.layers.view},
        {.binding = 4, .textureView = s_surface.tiles.view},
        {.binding = 5, .textureView = s_surface.masks.view},
        {.binding = 6, .sampler = s_layerSamp},
        {.binding = 7, .sampler = s_maskSamp},
        {.binding = 8, .textureView = s_surface.color.view},
        {.binding = 9, .textureView = s_shade.view},
        {.binding = 10, .textureView = s_surface.detail.view},
        {.binding = 11, .textureView = s_surface.cloud.view},
    };
    const wgpu::BindGroupDescriptor bgd{.label = "terrain", .layout = pp.bgl, .entryCount = 12, .entries = bge};
    const wgpu::BindGroup bg = ctx.device.CreateBindGroup(&bgd);
    pass.SetPipeline(pp.pipeline);
    pass.SetBindGroup(0, bg);
    for (u32 s = 0; s < kSteps; s++) {
        if (!p.count[s]) continue;
        const u32 n = kTerrainChunkCells >> s;  // quads along a side
        pass.Draw((n + 2) * (n + 2) * 6, p.count[s], 0, p.first[s]);
    }
    // the water plane, after the ground (only when it is on: 55k vertices otherwise thrown away by vs_water)
    if (!p.water) return;
    pass.SetPipeline(pp.water);
    pass.SetBindGroup(0, bg);
    pass.Draw(96 * 96 * 6, 1, 0, 0);  // (kWaterGrid in the shader)
}

float s_viewTan[2] = {0.f, 0.f};  // terrainViewTan (the last main view's)

}  // namespace

bool terrainViewTan(float& tanX, float& tanY) {
    if (!(s_viewTan[0] > 0.f && s_viewTan[1] > 0.f && s_viewTan[0] < 100.f && s_viewTan[1] < 100.f)) return false;
    tanX = s_viewTan[0], tanY = s_viewTan[1];
    return true;
}

void terrainDraw(const TerrainFrame& f, const float ambient[3], const float sun[3]) {
    if (!f.heights || f.chunks.empty() || (aurora::gfx::is_offscreen() && !secondView())) return;
    const auto& gx = aurora::gx::g_gxState;
    if (gx.projType != GX_PERSPECTIVE) return;
    if (s_type == aurora::gfx::InvalidDrawType) s_type = aurora::gfx::register_draw_type({.label = "terrain", .draw = draw});
    {
        std::lock_guard lock(s_latestLock);
        if (s_latest != f.heights) s_latest = f.heights;
        if (f.surface && s_latestSurface != f.surface) s_latestSurface = f.surface;
    }
    Uniforms u{};
    // the projection as Aurora's own vertex shaders get it (command_processor.cpp shader_projection)
    auto proj = gx.proj;
    if constexpr (aurora::gx::UseReversedZ) proj.m2 = proj.m2 * aurora::Vec4<float>{-1.f, -1.f, -1.f, -1.f};
    else proj.m2 = proj.m2 + proj.m3;
    aurora::gx::apply_widescreen_scale(proj);
    for (int r = 0; r < 4; r++)
        for (int c = 0; c < 4; c++) u.proj[r * 4 + c] = proj[r][c];
    if (!aurora::gfx::is_offscreen() && u.proj[15] == 0.f && std::abs(u.proj[0]) > 1e-6f && std::abs(u.proj[5]) > 1e-6f) {
        // (terrainViewTan: a perspective's x and y scales are 1 / the half-angle tangents)
        s_viewTan[0] = 1.f / std::abs(u.proj[0]);
        s_viewTan[1] = 1.f / std::abs(u.proj[5]);
    }
    memcpy(u.view, f.view, sizeof u.view);
    const auto& vp = gx.logicalViewport;
    u.depthRange[0] = aurora::gx::UseReversedZ ? 1.f - vp.zfar : vp.znear;
    u.depthRange[1] = vp.zfar - vp.znear;
    // how far the ground may reach: the projection's own far (z = 0 or z = w straight ahead) and, nearer, where its
    // depth comes within 1e-5 of the cleared depth: skyboxes (gx_bridge.cpp skyCube) are drawn just in front of the
    // cleared depth after the ground, depth tested, and covered everything past about 0.998 of the far distance
    float far = f.far;
    {
        const float z2 = u.proj[8 + 2], z3 = u.proj[8 + 3], w2 = u.proj[12 + 2], w3 = u.proj[12 + 3];
        float projFar = 0.f;
        if (z2 != 0.f) projFar = std::max(projFar, z3 / z2);
        if (z2 != w2) projFar = std::max(projFar, (z3 - w3) / (z2 - w2));
        if (projFar > 100.f && projFar < 1e9f) far = std::min(far, projFar);
        // a point straight ahead at distance d: z/w = (z3 - z2 d) / (w3 - w2 d), then the viewport's x + y z/w
        float skyFar = 0.f;
        const float y = u.depthRange[1];
        if (std::abs(y) > 1e-6f) {
            const float e = (1e-5f - u.depthRange[0]) / y;
            const float den = z2 - e * w2;
            if (den != 0.f) skyFar = (z3 - e * w3) / den;
        }
        if (skyFar > 100.f && skyFar < far) far = skyFar;
        static float s_loggedFar = 0.f, s_loggedProj = 0.f;
        if (std::abs(f.far - s_loggedFar) > 0.01f * s_loggedFar + 1.f ||
            std::abs(projFar - s_loggedProj) > 0.01f * std::abs(s_loggedProj) + 1.f) {
            s_loggedFar = f.far, s_loggedProj = projFar;
            rt::lua::log("terrain: far %g (view), projection far %g, in front of the sky %g, used %g", f.far, projFar,
                         skyFar, far);
        }
    }
    u.depthRange[2] = far;
    // the game's fog turns everything near the far distance into the fog colour (black in space), which hides the planet
    // from high up: its strength fades out as the eye climbs from 40% to 80% of the far distance above the ground
    {
        const float* m = f.view;
        const float eyeY = -(m[1] * m[3] + m[5] * m[7] + m[9] * m[11]);
        const float t = std::clamp(((eyeY - f.origin[1]) - 0.4f * far) / (0.4f * far), 0.f, 1.f);
        u.depthRange[3] = 1.f - t * t * (3.f - 2.f * t);
        static int s_loggedFog = -1;
        const int fogKey = int(gx.fog.type) * 1000000 + int(gx.fog.color[0] * 99) * 10000 + int(gx.fog.color[1] * 99) * 100 +
                           int(gx.fog.color[2] * 99);
        if (fogKey != s_loggedFog) {
            s_loggedFog = fogKey;
            rt::lua::log("terrain: fog type %d colour %.2f %.2f %.2f, a %g b %g c %g", int(gx.fog.type), gx.fog.color[0],
                         gx.fog.color[1], gx.fog.color[2], gx.fog.a, gx.fog.b, gx.fog.c);
        }
    }
    u.originCell[0] = f.origin[0], u.originCell[1] = f.origin[1], u.originCell[2] = f.origin[2];
    u.originCell[3] = f.cellX;
    u.fog[0] = f.cellZ;
    u.fog[1] = gx.fog.a, u.fog[2] = gx.fog.b, u.fog[3] = gx.fog.c;
    for (int i = 0; i < 3; i++) u.fogColor[i] = gx.fog.color[i];
    u.fogColor[3] = float(int(gx.fog.type));
    for (int i = 0; i < 3; i++) {
        u.color[i] = f.color[i];
        u.tint[i] = f.tint[i];
        u.ambient[i] = ambient[i] * f.ambient;  // (the level's own ambient or a default, filtered: terrainMarker)
        u.sunColor[i] = sun[i] * f.sun;
    }
    if (f.hasSun) {
        u.sunColor[3] = 1.f;
        for (int i = 0; i < 3; i++) u.sunDir[i] = f.sunDir[i];
    }
    u.surface[1] = -1.f;
    if (f.surface) {
        for (u32 l = 0; l < 16; l++) {
            memcpy(u.layerMtx[2 * l], f.surface->layerMtx[l], 4 * sizeof(float));
            memcpy(u.layerMtx[2 * l + 1], f.surface->layerMtx[l] + 4, 4 * sizeof(float));
            u.layerTex[l] = f.surface->layerTex[l];
        }
        u.surface[0] = 1.f;
        u.surface[1] = float(f.surface->cutout);
        u.surface[2] = f.surface->colorScale;
    }
    u.surface[3] = f.shadows && !f.heights->shade.empty() ? 1.f : 0.f;
    u.outer[0] = f.outer ? 1.f : 0.f;
    u.outer[1] = f.mountains;
    u.outer[2] = f.curve;
    u.planet[0] = 1.f;  // (always opaque now: the shader planet fades in over it, PlanetFrame::overlay)
    u.planet[1] = f.night;
    u.planet[2] = f.planetH;
    u.planet[3] = std::clamp(f.alpha, 0.f, 1.f);
    u.cloudOn[1] = f.view[1], u.cloudOn[2] = f.view[5], u.cloudOn[3] = f.view[9];  // (world up, view space)
    u.outer[3] = f.flatRadius;
    if (f.surface && f.detail) {
        u.detail[0] = f.surface->detailScale;
        u.detail[1] = f.bumpLight[3];
        for (int i = 0; i < 3; i++) u.bumpT[i] = f.bumpT[i], u.bumpB[i] = f.bumpB[i], u.bumpLight[i] = f.bumpLight[i];
    }
    for (u32 l = 0; l < 4; l++) u.morphStart[l] = f.morphStart[l], u.morphScale[l] = f.morphScale[l];
    if (f.water) {
        u.water[0] = f.waterY, u.water[1] = f.waterLava ? 2.f : 1.f, u.water[2] = std::clamp(f.waterClear, 0.f, 1.f);
        u.water[3] = std::clamp(f.waterWaves, 0.f, 3.f);
        for (int i = 0; i < 3; i++) u.waterColor[i] = f.waterColor[i];
        u.waterColor[3] = std::clamp(f.waterGlint, 0.f, 3.f);
        u.waterTime[0] = f.time;
    }
    u.morph[0] = float(f.morphLevels);
    u.morph[1] = f.camModel[0], u.morph[2] = f.camModel[1];
    u.morph[3] = f.fade ? (f.patchesNear ? 2.f : 1.f) : 0.f;  // (2: the colour map near too, the ripples kept)
    if (f.surface && f.clouds) {
        u.cloud[0] = f.surface->cloudScale[0], u.cloud[1] = f.surface->cloudScale[1];
        u.cloud[2] = f.cloudOffset[0], u.cloud[3] = f.cloudOffset[1];
        u.cloudOn[0] = 1.f;
    }
    // the chunks, grouped by step
    std::vector<u32> list;
    list.reserve(f.chunks.size() * 4);
    Payload p{};
    p.version = f.heights->version;
    p.surfaceVersion = f.surface ? f.surface->version : 0;
    p.water = f.water ? 1u : 0u;
    for (u32 s = 0; s < kSteps; s++) {
        p.first[s] = u32(list.size() / 4);
        for (const TerrainChunk& c : f.chunks) {
            if (c.step != (1u << s)) continue;
            u32 skirt;
            memcpy(&skirt, &c.skirt, 4);
            list.insert(list.end(), {u32(c.x), u32(c.z), c.step, skirt});
        }
        p.count[s] = u32(list.size() / 4) - p.first[s];
    }
    if (list.empty()) return;
    p.uniforms = aurora::gfx::push_uniform(reinterpret_cast<const uint8_t*>(&u), sizeof u);
    p.chunks = aurora::gfx::push_storage(reinterpret_cast<const uint8_t*>(list.data()), list.size() * sizeof(u32));
    if (!p.uniforms.size || !p.chunks.size) return;
    aurora::gfx::push_custom_draw(s_type, &p, sizeof p);
}

std::string gxSnapshot() {
    aurora::gx::fifo::drain();
    const auto& gx = aurora::gx::g_gxState;
    std::string o;
    char line[256];
    auto put = [&](const char* fmt, auto... a) {
        std::snprintf(line, sizeof line, fmt, a...);
        o += line;
    };
    auto v4 = [](const aurora::Vec4<float>& v, int i) { return double(v.m[i]); };
    o += ("GX state after the game's ground draw (GX numbers: colour args 0 CPREV 1 APREV 2 C0 3 A0 4 C1 5 A1 6 C2 7 A2 "
        "8 TEXC 9 TEXA 10 RASC 11 RASA 12 ONE 13 HALF 14 KONST 15 ZERO; out 0 PREV 1 REG0 2 REG1 3 REG2; scale 0 x1 "
        "1 x2 2 x4 3 /2; channel 0 COLOR0 1 COLOR1 4 COLOR0A0 5 COLOR1A1 255 none)\n");
    put("stages %u, channels %u, texgens %u\n", unsigned(gx.numTevStages), unsigned(gx.numChans),
        unsigned(gx.numTexGens));
    for (u32 i = 0; i < gx.numTevStages && i < gx.tevStages.size(); i++) {
        const auto& t = gx.tevStages[i];
        put("stage %u: order coord %d map %d chan %d | colour in %d %d %d %d op %d bias %d scale %d clamp %d out %d | "
            "alpha in %d %d %d %d op %d scale %d out %d | kc %d ka %d\n",
            i, int(t.texCoordId), int(t.texMapId), int(t.channelId), int(t.colorPass.a), int(t.colorPass.b),
            int(t.colorPass.c), int(t.colorPass.d), int(t.colorOp.op), int(t.colorOp.bias), int(t.colorOp.scale),
            int(t.colorOp.clamp), int(t.colorOp.outReg), int(t.alphaPass.a), int(t.alphaPass.b), int(t.alphaPass.c),
            int(t.alphaPass.d), int(t.alphaOp.op), int(t.alphaOp.scale), int(t.alphaOp.outReg), int(t.kcSel),
            int(t.kaSel));
    }
    for (u32 i = 0; i < gx.colorRegs.size(); i++)
        put("colour register %u (%s): %.4f %.4f %.4f %.4f\n", i, i ? "REG" : "PREV", v4(gx.colorRegs[i], 0),
            v4(gx.colorRegs[i], 1), v4(gx.colorRegs[i], 2), v4(gx.colorRegs[i], 3));
    for (u32 i = 0; i < gx.kcolors.size(); i++)
        put("konst %u: %.4f %.4f %.4f %.4f\n", i, v4(gx.kcolors[i], 0), v4(gx.kcolors[i], 1), v4(gx.kcolors[i], 2),
            v4(gx.kcolors[i], 3));
    static const char* chanNames[] = {"COLOR0", "ALPHA0", "COLOR1", "ALPHA1"};
    for (u32 i = 0; i < gx.colorChannelConfig.size(); i++) {
        const auto& c = gx.colorChannelConfig[i];
        const auto& st = gx.colorChannelState[i];
        put("%s: lighting %d, material src %d (0 register 1 vertex), ambient src %d, diffuse %d, atten %d, material "
            "%.4f %.4f %.4f %.4f, ambient %.4f %.4f %.4f %.4f, lights %s\n",
            i < 4 ? chanNames[i] : "?", int(c.lightingEnabled), int(c.matSrc), int(c.ambSrc), int(c.diffFn),
            int(c.attnFn), v4(st.matColor, 0), v4(st.matColor, 1), v4(st.matColor, 2), v4(st.matColor, 3),
            v4(st.ambColor, 0), v4(st.ambColor, 1), v4(st.ambColor, 2), v4(st.ambColor, 3),
            st.lightMask.to_string().c_str());
    }
    for (u32 i = 0; i < gx.lights.size(); i++) {
        const auto& l = gx.lights[i];
        put("light %u: colour %.4f %.4f %.4f %.4f, pos %g %g %g, dir %g %g %g\n", i, v4(l.color, 0), v4(l.color, 1),
            v4(l.color, 2), v4(l.color, 3), v4(l.pos, 0), v4(l.pos, 1), v4(l.pos, 2), v4(l.dir, 0), v4(l.dir, 1),
            v4(l.dir, 2));
    }
    return o;
}

}  // namespace rt::gfx
