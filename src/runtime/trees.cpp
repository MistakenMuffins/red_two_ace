// Ground trees in custom levels through the game's own ground decoration system (trees.h).
//
// How the game does it (decoded 2026-12-12, API\research\decode-1212\DECODE-1212.md item 58): the trees are not
// objects. LevelInitSystems calls GroundPropsCreate? 7FCA2E08(&[0x80095F70]), which makes the 0x40-byte manager and
// runs GroundPropsBuild? 7FCA31A8: every level record of class 0x91 (LevelRecordIndex? 7FC1EEA8 walks the record
// table [0x7FDECF10] +0x50 count / +0x54 pointers, record +0 class, +4 its index from 1) becomes a tree: +0x10
// position, +0x1C / +0x20 / +0x24 rotation in degrees (RecordReadTransform? 7FC22824), +0x4C pointer to the model
// name (its LODs "<name>_1".. found by ModelResourceExists), +0x50 kind (0 tree, 1 canopy "tree top"), +0x58 y from
// the heightmap (HeightTerrainSample? 7FCB34EC). Random tint, spatial tree, LOD and collision (CollisionHandlerAdd?)
// all come with it; GameFrame draws it (GroundPropsDraw? 7FCA2EC4); LevelUnload frees it (GroundPropsFree? 7FCA2EF0).
//
// What this file does: after a change, on the game thread, it frees the manager (GroundPropsFree?), writes our trees
// as class 0x91 records into a heap block, points the record table's +0x50 / +0x54 at them for the length of one
// GroundPropsCreate? call, then puts the table back and frees the block (the build copies what it needs). The
// models come from their own level as a donor pack kept until the level's end (assets::loadModelsNow).
// Custom levels only: an original mission's own trees are never touched.
//
// Detail (2026-12-12: "very low poly"): a tree's LOD is int(distance / 600) in GroundPropsDrawItems 7FCA3DC4
// (0x80098F88) and it draws out to 4000 (0x80098F7C): graphics.json tree_detail_distance / ground_prop_distance scale
// those for every level (gfx_settings.cpp hle_GroundPropsDrawItems; the launcher's GRAPHICS rows).
//
// Canopy (the Yavin screenshot: a green carpet of tree tops hides the trunks): a kind-1 0x91 record names the
// canopy model (Yavin: gfxyavintreetop1). GroundPropsBuild? (7FCA3680) turns it into a grid only when the current
// level [0x7FDE822C] is 17 or 6: cell = the canopy model's radius (+0x28), n = (1000 + cell - 1) / cell capped at 30
// (+0x24), (2n+1)^2 items (+0x26) that follow the camera (CanopyGridCol? 7FCA5068 / CanopyGridRow? 7FCA4CF4 re-place
// a row as it scrolls: jittered +-0.3 cell, y = HeightTerrainSample?, random yaw and tint) and only where the ground
// is higher than +0x2C (50 on l17, -290 on l06). Canopy items draw out to 1000 with a LOD step of 200. So rebuild()
// writes level 17 for the one GroundPropsCreate? call, then sets +0x2C to our `above` height (default: everywhere).
// Saved in the "trees" list as the game does: one entry with "canopy": true.
// Painted forests (2026-12-12: packed trees were too slow and looked wrong; "you paint the canopy, the trees just
// auto-outline around as you drag", "and adjust and change shape"): Yavin's own way, a canopy over the forest with trees
// along its edges only. The canopy's area is a set of kAreaCell squares (trees.canopy_paint / canopy_erase: the level
// editor's TREE BRUSH WALL); with any, hle_CanopyGridRow (hooks.txt) runs the game's row placement, then hides an item
// outside the area (+0x17 = 0) and lifts the rest so the canopy model's top stands `height` over the ground (0: the
// first tree model's top, model boxes, model_bounds.h). No area: Yavin's way, over all the ground. trees.canopy_edge gives
// the area's edge cells for a caller to line with trees.
//
// Size (2026-12-12: "make the trees taller"): the record's scale is unused, but each built item (manager +0x18,
// 0x1C each: +0 position, +0xC..+0x14 its 3x3 turn as s8 (127 = 1; +0xF..+0x11 the up axis, which the canopy's sink
// scales alone), +0x15 u8 size (128 = 1, the build writes 0x80; GroundPropsDrawItems multiplies the turn by it)) can
// grow: after the build applySizes() finds each sized tree's item by its x / z and writes size = the larger of height
// and width, and shrinks the other axes to match. So height and width each go 0.25 to 1.99. Collision stays the
// game's own (the model's radius): a craft passes through the top of a tall tree.
#include "trees.h"
#include "camera_api.h"
#include "control.h"

#include "custom_level.h"
#include "gfx/gx_bridge.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "level_assets.h"
#include "model_bounds.h"
#include "runtime.h"
#include "terrain.h"
#include "weapon_models.h"
#include "world_spawn.h"

#include <algorithm>
#include <cctype>
#include <deque>
#include <cmath>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace rt::trees {
namespace {

constexpr gaddr::GameAddr kManagerSlot{0x80095F70u};  // [r13 - 0x4E30]: the ground decoration manager (0 none)
constexpr u32 kClassTree = 0x91;
constexpr u32 kRecSize = 0x80, kNameAt = 0x5C, kNameMax = kRecSize - kNameAt - 1;
constexpr size_t kMaxSprites = 150000;  // sprite trees (ours, not the game's list): the draw keeps to a vertex budget
                                         // (weapon_models.cpp), so the count is not held down by the frame buffers
constexpr size_t kMaxTrees = 8000;  // (items +0x22 is an s16; the original Yavin has ~1,100)
constexpr int kTreeLevel = 17;
constexpr u32 kCanopyAboveAt = 0x2C;  // manager +0x2C: canopy only where the ground is higher (f32)
constexpr float kCanopyEverywhere = -100000.f;

using Tree = PlacedTree;  // (height / width: applySizes)
constexpr float kSizeMin = 0.25f, kSizeMax = 1.99f;
constexpr float kSpriteSizeMax = 10.f;  // (sprite trees: ours to draw, no item byte; 2026-12-15 "like 500%")
std::vector<Tree> s_trees;
u64 s_treesGen = 0;  // bumped on every change to s_trees (the free() grid)
float sizeMax(const std::string& model);
std::vector<Sprite> s_sprites;  // (the sprite trees as drawn: made in frame() after a change)
// the sprite trees' trunks (trunkSweep), in a grid of kTrunkCell cells; made with s_sprites
struct Trunk {
    float x, z, y0, y1, r;
};
constexpr float kTrunkCell = 128.f;
constexpr float kTrunkShare = 0.022f;  // trunk radius / tree height (tools\sprite_trees: 1.6 m at 77 m, 0.55 at 29)
std::vector<Trunk> s_trunks;
std::unordered_map<u64, std::vector<u32>> s_trunkGrid;
float s_trunkReach = 0;  // the widest trunk (the grid lookup grows by it)
float spriteTop(const std::string& model);
bool s_dirty = false;

struct Canopy {
    bool on = false;
    std::string model = "gfxyavintreetop1";
    float above = kCanopyEverywhere;
    float height = 0;  // its top over the ground with an area (0: the first tree model's top)
} s_canopy;

// the canopy's area (painted): cells of kAreaCell, x and z / kAreaCell rounded down
constexpr float kAreaCell = 64.f;
constexpr size_t kMaxAreaCells = 400000;
std::unordered_set<u64> s_area;
u64 cellKey(int cx, int cz) { return (u64(u32(cx)) << 32) | u32(cz); }
int cellOf(float v) { return int(std::floor(v / kAreaCell)); }
bool inArea(float x, float z) { return s_area.count(cellKey(cellOf(x), cellOf(z))) != 0; }
// the area as runs [cz, first cx, last cx] (level.json "area", cells of "cell") and back
nlohmann::ordered_json areaRuns(const std::unordered_set<u64>& cells) {
    std::map<int, std::vector<int>> rows;
    for (const u64 k : cells) rows[int(u32(k))].push_back(int(u32(k >> 32)));
    nlohmann::ordered_json runs = nlohmann::ordered_json::array();
    for (auto& [cz, xs] : rows) {
        std::sort(xs.begin(), xs.end());
        for (size_t i = 0; i < xs.size();) {
            size_t e = i;
            while (e + 1 < xs.size() && xs[e + 1] == xs[e] + 1) e++;
            runs.push_back({cz, xs[i], xs[e]});
            i = e + 1;
        }
    }
    return runs;
}
void readRuns(const nlohmann::json& j, std::unordered_set<u64>& cells) {
    if (!j.contains("area") || !j["area"].is_array() || j.value("cell", kAreaCell) != kAreaCell) return;
    for (const auto& r : j["area"])
        if (r.is_array() && r.size() == 3 && r[0].is_number_integer() && r[1].is_number_integer() && r[2].is_number_integer())
            for (int cx = r[1].get<int>(); cx <= r[2].get<int>() && cells.size() < kMaxAreaCells; cx++)
                cells.insert(cellKey(cx, r[0].get<int>()));
}

// The forest area (2026-12-17: "fill the entire playable area with trees, then a paint that clears a path, then the
// largest sections get walled"): cells of kAreaCell where sprite trees grow by themselves. They are not in s_trees:
// each cell's trees come from its place and the forest's seed (a grid `gap` apart, each point moved at random up to
// 0.4 gap, `density` of the points kept, so two never stand closer than 0.2 gap), made in buildSprites; the save holds
// the cells and the settings only. None grow on raised ground (an inner canopy cell, all 8 neighbours in s_area too,
// as the TREE BRUSH's ground() lifts: editor\trees_brush.cpp) or within `margin` of it. forestWall turns a forest's deep middles into canopy
// area, for the editor to raise (its AUTO-WALL). They take the sprite trees' room left after the placed ones.
// Layers (2026-12-17: "I couldn't have 2 trees here, then paint the floor with a bush"): each layer has its own models
// and settings and its own cells; a cell can be in several (trees with a bush floor under them). The editor paints with
// the layer of its current pick (trees.forest_layer finds it, or makes a new one), so another pick leaves the rest be.
struct Forest {
    std::vector<std::string> models;  // (sprite models only)
    float gap = 48, density = 0.85f, height = 1, width = 1, variety = 0, margin = 40;
    u32 seed = 1;
    bool operator==(const Forest&) const = default;
};
struct Layer {
    Forest f;
    std::unordered_set<u64> cells;
    size_t trees = 0;  // grown in the last build
};
constexpr size_t kMaxLayers = 32;
std::vector<Layer> s_layers;  // (ids from 1: index + 1; kept for the session, empty ones left out of the save)
bool inForest(u64 k) {
    for (const Layer& l : s_layers)
        if (l.cells.count(k)) return true;
    return false;
}
size_t forestCells() {  // (the cells in any layer)
    if (s_layers.size() == 1) return s_layers[0].cells.size();
    std::unordered_set<u64> all;
    for (const Layer& l : s_layers) all.insert(l.cells.begin(), l.cells.end());
    return all.size();
}
Layer* layerOf(int id) { return id >= 1 && size_t(id) <= s_layers.size() ? &s_layers[size_t(id - 1)] : nullptr; }
size_t s_forestTrees = 0;   // grown in the last build
bool s_forestFull = false;  // the last build ran out of room (kMaxSprites)
u32 mix(u32 h) {
    h ^= h >> 16, h *= 0x7FEB352Du, h ^= h >> 15, h *= 0x846CA68Bu, h ^= h >> 16;
    return h;
}
bool s_canopyFilter = false;  // the built canopy keeps to s_area
float s_canopyTop = 0;        // the canopy model's own top (its box)
float s_canopyLift = 0;       // where its top goes over the ground

float modelTop(const std::string& m) {
    static std::map<std::string, float> cache;
    if (const auto it = cache.find(m); it != cache.end()) return it->second;
    modelbounds::Box b;
    if (!modelbounds::localBox(m, b)) return 0.f;  // (not cached: the disc index may come later)
    return cache[m] = b.mx[1];
}

std::string s_lastError;


std::string lower(std::string s) {
    for (char& ch : s) ch = char(std::tolower(static_cast<unsigned char>(ch)));
    return s;
}

// every model the trees name, and their LODs, that the disc has and the registry doesn't yet: one donor pack
bool loadModels(Ctx& c, std::set<std::string>& missing) {
    std::vector<std::string> want;
    std::set<std::string> names;
    for (const Tree& t : s_trees)
        if (!isSprite(t.model)) names.insert(t.model);  // (sprite trees: ours, not on the disc)
    if (s_canopy.on) names.insert(s_canopy.model);
    for (const std::string& n : names) {
        for (int k = 0; k <= 3; k++) {
            const std::string m = k == 0 ? n : n + "_" + std::to_string(k);
            if (assets::modelLoaded(m)) continue;
            if (!assets::models(m, kTreeLevel).empty()) want.push_back(m);
            else if (k == 0) missing.insert(n);
        }
    }
    if (want.empty()) return true;
    std::string why;
    if (!assets::loadModelsNow(c, want, kTreeLevel, why)) {
        s_lastError = "loading the tree models failed: " + why;
        logf("trees", "%s", s_lastError.c_str());
        return false;
    }
    return true;
}

// the sized trees' items, found by their x / z (the build orders items by model, not as our list)
// FOREST TINT (terrain::forestTintFactor, 2026-12-12): an item's colour (+0x19 r, +0x1A g, +0x1B b: the game's
// random tint, which GroundPropsDrawItems hands the model, MeshColourSet) times the forest's factor, once when it is made
float s_tintSeen[3] = {1.f, 1.f, 1.f};  // the factor the items were made with (another: built again)
void tintItem(u32 it, const float f[3]) {
    auto rd8 = [](u32 a) { return u8(peekGuest32(a & ~3u) >> (24 - 8 * (a & 3))); };
    for (int c = 0; c < 3; c++) wr8(it + 0x19 + u32(c), u8(std::clamp(float(rd8(it + 0x19 + u32(c))) * f[c], 0.f, 255.f)));
}

void applySizes(u32 manager, const std::vector<const Tree*>& use) {
    std::map<std::pair<u32, u32>, const Tree*> at;
    for (const Tree* t : use)
        if (t->height != 1.f || t->width != 1.f) at[{fbits(t->x), fbits(t->z)}] = t;
    const u32 items = pk32(manager + 0x18);
    if (at.empty() || !guestPtr(items)) return;
    const u32 n = pk32(manager + 0x20) & 0xFFFF;  // +0x22: the trees (the canopy's items follow)
    auto rd8 = [](u32 a) { return u8(peekGuest32(a & ~3u) >> (24 - 8 * (a & 3))); };
    for (u32 i = 0; i < n; i++) {
        const u32 it = items + i * 0x1C;
        const auto f = at.find({pk32(it), pk32(it + 8)});
        if (f == at.end()) continue;
        const float h = f->second->height, w = f->second->width;
        const int size = std::clamp(int(std::lround(std::max(h, w) * 128.f)), 1, 255);
        const float m = size / 128.f;
        for (u32 k = 0; k < 9; k++) {
            const float scale = (k >= 3 && k < 6 ? h : w) / m;  // (+0xF..+0x11: the up axis)
            const int v = std::clamp(int(std::lround(float(s8(rd8(it + 0xC + k))) * scale)), -127, 127);
            wr8(it + 0xC + k, u8(s8(v)));
        }
        wr8(it + 0x15, u8(size));
    }
}

// the forest area's trees (every layer in turn), each through `add`, up to the sprite trees' room left
template <typename Add>
void growForest(const Add& add) {
    s_forestTrees = 0, s_forestFull = false;
    for (Layer& l : s_layers) l.trees = 0;
    if (s_layers.empty()) return;
    size_t room = kMaxSprites > s_sprites.size() ? kMaxSprites - s_sprites.size() : 0;
    std::unordered_set<u64> inner;  // (raised: the canopy area's cells with all 8 neighbours in it)
    for (const u64 k : s_area) {
        const int cx = int(u32(k >> 32)), cz = int(u32(k));
        bool all = true;
        for (int dz = -1; dz <= 1 && all; dz++)
            for (int dx = -1; dx <= 1 && all; dx++) all = s_area.count(cellKey(cx + dx, cz + dz)) != 0;
        if (all) inner.insert(k);
    }
    const auto raised = [&](float x, float z, float margin) {
        if (inner.empty()) return false;
        const int cx = cellOf(x), cz = cellOf(z);
        for (int dz = -1; dz <= 1; dz++)
            for (int dx = -1; dx <= 1; dx++) {
                if (!inner.count(cellKey(cx + dx, cz + dz))) continue;
                if (dx == 0 && dz == 0) return true;
                const float x0 = float(cx + dx) * kAreaCell, z0 = float(cz + dz) * kAreaCell;
                const float ox = std::max({x0 - x, 0.f, x - (x0 + kAreaCell)}), oz = std::max({z0 - z, 0.f, z - (z0 + kAreaCell)});
                if (ox * ox + oz * oz < margin * margin) return true;
            }
        return false;
    };
    Tree t;
    for (Layer& l : s_layers) {
        const Forest& f = l.f;
        std::vector<std::string> models;
        for (const std::string& m : f.models)
            if (isSprite(m)) models.push_back(m);
        if (models.empty() || l.cells.empty()) continue;
        std::vector<u64> cells(l.cells.begin(), l.cells.end());  // (sorted: when full, the same ones miss out)
        std::sort(cells.begin(), cells.end());
        const float gap = std::max(8.f, f.gap), margin = std::max(0.f, f.margin);
        const u32 keep = u32(std::clamp(f.density, 0.f, 1.f) * 65536.f);
        for (const u64 k : cells) {
            if (inner.count(k)) continue;
            const float x0 = float(int(u32(k >> 32))) * kAreaCell, z0 = float(int(u32(k))) * kAreaCell;
            // (each grid point belongs to the cell its unmoved spot is in)
            for (int gz = int(std::ceil(z0 / gap)); float(gz) * gap < z0 + kAreaCell; gz++)
                for (int gx = int(std::ceil(x0 / gap)); float(gx) * gap < x0 + kAreaCell; gx++) {
                    const u32 h = mix(u32(gx) * 0x9E3779B1u ^ mix(u32(gz) * 0x85EBCA77u ^ f.seed));
                    if ((h & 0xFFFF) >= keep) continue;
                    const u32 h2 = mix(h + 0x68E31DA4u), h3 = mix(h2 + 0x1B56C4E9u);
                    t.x = (float(gx) + (float(h2 & 0xFFFF) / 65535.f - 0.5f) * 0.8f) * gap;
                    t.z = (float(gz) + (float(h2 >> 16) / 65535.f - 0.5f) * 0.8f) * gap;
                    if (raised(t.x, t.z, margin)) continue;
                    if (!room) return void(s_forestFull = true);
                    room--;
                    const float v = 1.f + (float(h3 & 0xFFFF) / 65535.f * 2.f - 1.f) * f.variety;
                    t.model = models[(h >> 16) % models.size()];
                    t.yaw = float((h3 >> 16) % 360);
                    t.y = 0, t.ground = true;
                    t.height = std::clamp(f.height * v, kSizeMin, kSpriteSizeMax);
                    t.width = std::clamp(f.width * v, kSizeMin, kSpriteSizeMax);
                    add(t);
                    l.trees++, s_forestTrees++;
                }
        }
    }
}

// forest_wall: the forest's cells at least `depth` cells from any cell outside it (8 neighbours a step), in groups
// (touching, 8 neighbours) of `minCells` or more, go into the canopy area. Their boxes (cells), largest first
struct WallBox {
    int cells, cx0, cz0, cx1, cz1;
};
std::vector<WallBox> forestWall(int depth, int minCells) {
    std::vector<WallBox> out;
    std::unordered_set<u64> forest;  // (every layer's cells)
    for (const Layer& l : s_layers) forest.insert(l.cells.begin(), l.cells.end());
    if (forest.empty() || depth < 1) return out;
    std::unordered_map<u64, int> dist;  // (forest cells: steps to the nearest cell outside)
    std::deque<u64> q;
    for (const u64 k : forest) {
        const int cx = int(u32(k >> 32)), cz = int(u32(k));
        bool edge = false;
        for (int dz = -1; dz <= 1 && !edge; dz++)
            for (int dx = -1; dx <= 1 && !edge; dx++) edge = !forest.count(cellKey(cx + dx, cz + dz));
        if (edge) dist[k] = 1, q.push_back(k);
    }
    while (!q.empty()) {
        const u64 k = q.front();
        q.pop_front();
        const int cx = int(u32(k >> 32)), cz = int(u32(k)), d = dist[k];
        for (int dz = -1; dz <= 1; dz++)
            for (int dx = -1; dx <= 1; dx++) {
                const u64 n = cellKey(cx + dx, cz + dz);
                if (!forest.count(n) || dist.count(n)) continue;
                dist[n] = d + 1, q.push_back(n);
            }
    }
    std::unordered_set<u64> seen;
    for (const auto& [k0, d0] : dist) {
        if (d0 <= depth || seen.count(k0)) continue;
        std::vector<u64> group{k0};
        seen.insert(k0);
        for (size_t i = 0; i < group.size(); i++) {
            const int cx = int(u32(group[i] >> 32)), cz = int(u32(group[i]));
            for (int dz = -1; dz <= 1; dz++)
                for (int dx = -1; dx <= 1; dx++) {
                    const u64 n = cellKey(cx + dx, cz + dz);
                    const auto it = dist.find(n);
                    if (it == dist.end() || it->second <= depth || seen.count(n)) continue;
                    seen.insert(n), group.push_back(n);
                }
        }
        if (int(group.size()) < minCells) continue;
        WallBox b{0, 1 << 30, 1 << 30, -(1 << 30), -(1 << 30)};
        for (const u64 k : group) {
            if (s_area.size() >= kMaxAreaCells) break;
            if (s_area.insert(k).second) b.cells++;
            const int cx = int(u32(k >> 32)), cz = int(u32(k));
            b.cx0 = std::min(b.cx0, cx), b.cz0 = std::min(b.cz0, cz), b.cx1 = std::max(b.cx1, cx), b.cz1 = std::max(b.cz1, cz);
        }
        if (b.cells) out.push_back(b);
    }
    std::sort(out.begin(), out.end(), [](const WallBox& a, const WallBox& b) { return a.cells > b.cells; });
    return out;
}

// the sprite trees' draw list (sorted by model: weapon_models.cpp looks each model up once); y from the ground where
// "ground" (the heightmap as it is now)
void buildSprites(Ctx& c) {
    s_sprites.clear();
    s_trunks.clear(), s_trunkGrid.clear(), s_trunkReach = 0;
    const auto add = [&](const Tree& t) {
        Sprite s;
        s.model = t.model;
        double y = t.y;
        if (t.ground) {
            double gy = 0;
            if (worldspawn::groundHeight(c, t.x, t.z, gy)) y = gy;
        }
        s.pos[0] = t.x, s.pos[1] = float(y), s.pos[2] = t.z;
        const float a = t.yaw * 3.14159265f / 180.f, cs = std::cos(a), sn = std::sin(a);
        const float m[9] = {cs * t.width, 0, sn * t.width, 0, t.height, 0, -sn * t.width, 0, cs * t.width};
        std::copy(m, m + 9, s.m);
        s.size = std::max(t.height, t.width);
        {  // (thin: a byte from the position, the same every build: the far bands keep the same trees each frame)
            u32 h = u32(std::lround(t.x * 4.f)) * 0x9E3779B1u ^ u32(std::lround(t.z * 4.f)) * 0x85EBCA77u;
            h ^= h >> 15, h *= 0x2C1B3C6Du, h ^= h >> 12;
            s.thin = u8(h & 255);
        }
        if (const float top = spriteTop(t.model); top > 0) {
            const float h = top * t.height, r = std::max(0.5f, h * kTrunkShare * t.width / t.height);
            s_trunks.push_back({s.pos[0], s.pos[2], s.pos[1] - 2.f, s.pos[1] + h, r});
            s_trunkReach = std::max(s_trunkReach, r);
        }
        s_sprites.push_back(std::move(s));
    };
    for (const Tree& t : s_trees)
        if (isSprite(t.model)) add(t);
    growForest(add);
    for (size_t i = 0; i < s_trunks.size(); i++)
        s_trunkGrid[cellKey(int(std::floor(s_trunks[i].x / kTrunkCell)), int(std::floor(s_trunks[i].z / kTrunkCell)))]
            .push_back(u32(i));
    std::stable_sort(s_sprites.begin(), s_sprites.end(), [](const Sprite& a, const Sprite& b) { return a.model < b.model; });
}

void rebuild(Ctx& c) {
    if (pk32(kManagerSlot)) ::rt::control::guestCall(c, gfn::GroundPropsFree, kManagerSlot);  // GroundPropsFree?: the old list and its collision
    bool anyGame = s_canopy.on;  // (only sprite trees: the game's list stays empty)
    for (const Tree& t : s_trees) anyGame = anyGame || !isSprite(t.model);
    if (!anyGame) return;

    std::set<std::string> missing;
    if (!loadModels(c, missing)) return;
    std::vector<const Tree*> use;
    for (const Tree& t : s_trees)
        if (!isSprite(t.model) && !missing.count(t.model) && assets::modelLoaded(t.model)) use.push_back(&t);
    if (!missing.empty()) {
        s_lastError = "no such model on the disc: " + *missing.begin();
        logf("trees", "%s (its trees are left out)", s_lastError.c_str());
    }
    const bool canopy = s_canopy.on && !missing.count(s_canopy.model) && assets::modelLoaded(s_canopy.model);
    if (use.empty() && !canopy) return;

    const u32 n = u32(use.size()) + (canopy ? 1 : 0);
    const u32 block = ::rt::control::guestCall(c, gfn::HeapAlloc, n * kRecSize + n * 4, 0);
    if (!guestPtr(block)) {
        s_lastError = "out of game memory for the tree records";
        logf("trees", "%s", s_lastError.c_str());
        return;
    }
    const u32 table = block + n * kRecSize;
    const bool heightmap = terrain::ownActive();
    const Tree canopyRec{s_canopy.model, 0, kCanopyEverywhere, 0, 0, false};  // (names the type, makes no item)
    for (u32 i = 0; i < n; i++) {
        const bool isCanopy = i == use.size();  // (last)
        const Tree& t = isCanopy ? canopyRec : *use[i];
        const u32 r = block + i * kRecSize;
        for (u32 o = 0; o < kRecSize; o += 4) wr32(r + o, 0);
        wr32(r + 0x00, kClassTree << 16);  // +0 class (u16)
        wr32(r + 0x04, (i + 1) << 16);     // +4 its index from 1 (u16)
        wr32(r + 0x08, kRecSize);
        wr32(r + 0x10, fbits(t.x)), wr32(r + 0x14, fbits(t.y)), wr32(r + 0x18, fbits(t.z));
        wr32(r + 0x20, fbits(t.yaw));  // (+0x1C / +0x24 pitch and roll stay 0: trees stand up)
        wr32(r + 0x28, fbits(1.f)), wr32(r + 0x2C, fbits(1.f)), wr32(r + 0x30, fbits(1.f));
        wr32(r + 0x4C, r + kNameAt);   // the model name (a pointer, as in a relocated record; +0x3C bit 2 clear)
        wr32(r + 0x50, isCanopy ? 1 : 0);  // kind: 0 tree, 1 canopy
        wr32(r + 0x58, (t.ground && heightmap) ? 1 : 0);
        const std::string& s = t.model;
        for (u32 k = 0; k < s.size() && k < kNameMax; k++) wr8(r + kNameAt + k, u8(s[k]));
        wr32(table + i * 4, r);
    }
    // the record table points at ours for one build, then is put back
    const u32 levelTables = pk32(gaddr::kLevelTables);
    if (!guestPtr(levelTables)) {
        ::rt::control::guestCall(c, gfn::HeapFree, block);
        return;
    }
    const u32 count = pk32(levelTables + 0x50), list = pk32(levelTables + 0x54);
    wr32(levelTables + 0x50, n);
    wr32(levelTables + 0x54, table);
    const u32 level = pk32(gaddr::kCurrentLevel);
    if (canopy) wr32(gaddr::kCurrentLevel, kTreeLevel);  // (the build makes the canopy grid on l17 / l06 only)
    ::rt::control::guestCall(c, gfn::GroundPropsCreate, kManagerSlot);  // GroundPropsCreate?: manager, GroundPropsBuild?, collision handler
    if (canopy) wr32(gaddr::kCurrentLevel, level);
    wr32(levelTables + 0x50, count);
    wr32(levelTables + 0x54, list);
    ::rt::control::guestCall(c, gfn::HeapFree, block);
    if (!pk32(kManagerSlot)) {
        s_lastError = "the game built no trees (models not found?)";
        logf("trees", "%s", s_lastError.c_str());
        return;
    }
    const u32 manager = pk32(kManagerSlot);
    // The build's item tree (DecorationTree: the manager's +4 root, +8 node array, +0xC leaf list) with every item in
    // one leaf (a few trees close together; the game's own levels always have many): DecorationTree::Finish 7FCA70C8
    // moves the root leaf into the leaf list (+4 = +0xC) and makes no node array (+8 = HeapAlloc(0) = 0), and
    // DecorationTree::Free 7FCA6858 then frees +4 (in place of the missing node array) and +0xC: the same block twice.
    // That broke the heap (the crash 2026-12-12 after one brush drop of 2 trees). A node array of our own in +8 is
    // what Free takes instead (nothing reads it: the root is a leaf).
    if (guestPtr(manager) && !pk32(manager + 8) && pk32(manager + 4) && pk32(manager + 4) == pk32(manager + 0xC)) {
        const u32 nodes = ::rt::control::guestCall(c, gfn::HeapAlloc, 0x14, 0);
        if (guestPtr(nodes)) wr32(manager + 8, nodes);
    }
    applySizes(manager, use);
    {
        float f[3];
        const bool tinted = terrain::forestTintFactor(f);
        for (int c = 0; c < 3; c++) s_tintSeen[c] = f[c];
        const u32 items = pk32(manager + 0x18), n = pk32(manager + 0x20) & 0xFFFF;  // (+0x22: the trees)
        if (tinted && guestPtr(items))
            for (u32 i = 0; i < n; i++) tintItem(items + i * 0x1C, f);
    }
    s_canopyFilter = canopy && !s_area.empty();
    if (s_canopyFilter) {
        // (the model boxes; Yavin's own when not known yet: tree tops at 98.5, the canopy piece's at 8.6, from the disc)
        s_canopyTop = modelTop(s_canopy.model);
        if (s_canopyTop <= 0) s_canopyTop = 8.6f;
        float treeTop = modelTop(use.empty() ? "gfxyavintree1" : use.front()->model), h = 0;
        if (treeTop <= 0) treeTop = 98.5f;
        for (const Tree* t : use) h += t->height / float(use.size());
        s_canopyLift = s_canopy.height > 0 ? s_canopy.height : treeTop * (use.empty() ? 1.f : h);
    }
    const bool grid = canopy && guestPtr(manager) && (pk32(manager + 0x24) & 0xFFFF) != 0;  // +0x26 grid width
    if (grid) wr32(manager + kCanopyAboveAt, fbits(s_canopy.above));
    s_lastError = canopy && !grid ? "the game made no canopy grid" : "";
    logf("trees", "%zu trees built%s", use.size(), grid ? " + canopy" : "");
}

bool treeFrom(const sol::table& t, Tree& out, std::string& why) {
    out.model = lower(t.get_or<std::string>("model", "gfxyavintree1"));
    if (out.model.empty() || out.model.size() > kNameMax) return why = "bad model name", false;
    const sol::optional<double> x = t["x"], z = t["z"];
    if (!x || !z) return why = "x and z are needed", false;
    out.x = float(*x), out.z = float(*z);
    const sol::optional<double> y = t["y"];
    out.y = y ? float(*y) : 0.f;
    out.ground = t.get_or("ground", !y.has_value());
    out.yaw = float(std::fmod(t.get_or("yaw", 0.0), 360.0));
    out.height = float(std::clamp(t.get_or("height", 1.0), double(kSizeMin), double(sizeMax(out.model))));
    out.width = float(std::clamp(t.get_or("width", 1.0), double(kSizeMin), double(sizeMax(out.model))));
    if (!std::isfinite(out.x) || !std::isfinite(out.y) || !std::isfinite(out.z) || !std::isfinite(out.yaw))
        return why = "not a number", false;
    return true;
}

sol::table treeTable(sol::state_view l, const Tree& t, size_t i) {
    sol::table r = l.create_table();
    r["index"] = i + 1, r["model"] = t.model, r["x"] = t.x, r["y"] = t.y, r["z"] = t.z, r["yaw"] = t.yaw,
    r["ground"] = t.ground, r["height"] = t.height, r["width"] = t.width;
    return r;
}

}  // namespace

nlohmann::ordered_json toJson() {
    nlohmann::ordered_json a = nlohmann::ordered_json::array();
    for (const Tree& t : s_trees) {
        nlohmann::ordered_json j;
        j["model"] = t.model;
        j["x"] = t.x, j["y"] = t.y, j["z"] = t.z;
        if (t.yaw != 0) j["yaw"] = t.yaw;
        if (!t.ground) j["ground"] = false;
        if (t.height != 1.f) j["height"] = t.height;
        if (t.width != 1.f) j["width"] = t.width;
        a.push_back(std::move(j));
    }
    if (s_canopy.on) {
        nlohmann::ordered_json j;
        j["model"] = s_canopy.model, j["canopy"] = true;
        if (s_canopy.above != kCanopyEverywhere) j["above"] = s_canopy.above;
        if (s_canopy.height > 0) j["height"] = s_canopy.height;
        if (!s_area.empty()) j["cell"] = kAreaCell, j["area"] = areaRuns(s_area);  // (the area as runs)
        a.push_back(std::move(j));
    }
    nlohmann::ordered_json layers = nlohmann::ordered_json::array();  // the forest area: each layer's settings and cells
    for (const Layer& l : s_layers) {
        if (l.cells.empty()) continue;
        nlohmann::ordered_json j;
        j["models"] = l.f.models;
        j["gap"] = l.f.gap, j["density"] = l.f.density, j["height"] = l.f.height, j["width"] = l.f.width;
        j["variety"] = l.f.variety, j["margin"] = l.f.margin, j["seed"] = l.f.seed;
        j["cell"] = kAreaCell, j["area"] = areaRuns(l.cells);
        layers.push_back(std::move(j));
    }
    if (!layers.empty()) {
        nlohmann::ordered_json j;
        j["forest"] = true, j["layers"] = std::move(layers);
        a.push_back(std::move(j));
    }
    return a;
}

namespace {
// a sprite tree's card height at size 1 (quickTop: the .glb's JSON only, once a model; 0: unknown)
float spriteTop(const std::string& model) {
    static std::map<std::string, float> tops;
    auto it = tops.find(model);
    if (it == tops.end()) {
        float top = 0;
        it = tops.emplace(model, wmodels::quickTop(model, top) ? top : 0.0f).first;
    }
    return it->second;
}
// the largest height / width a tree of `model` takes
float sizeMax(const std::string& model) { return isSprite(model) ? kSpriteSizeMax : kSizeMax; }
// how many game trees and sprite trees there are
void counts(size_t& games, size_t& sprites) {
    games = sprites = 0;
    for (const Tree& t : s_trees) (isSprite(t.model) ? sprites : games)++;
}
// room for one more tree of `model` (counts kept by the caller), counted in when there is
bool roomFor(const std::string& model, size_t& games, size_t& sprites) {
    if (isSprite(model)) return sprites < kMaxSprites ? (sprites++, true) : false;
    return games < kMaxTrees ? (games++, true) : false;
}

// no tree within `gap` of x, z: a grid of the trees (cells of 64), made again after a change
bool freeAt(float x, float z, float gap) {
    constexpr float kCell = 64.f;
    static std::unordered_map<u64, std::vector<u32>> grid;
    static u64 gridGen = ~0ull;
    const auto key = [](int cx, int cz) { return (u64(u32(cx)) << 32) | u32(cz); };
    if (gridGen != s_treesGen) {
        grid.clear();
        for (size_t i = 0; i < s_trees.size(); i++)
            grid[key(int(std::floor(s_trees[i].x / kCell)), int(std::floor(s_trees[i].z / kCell)))].push_back(u32(i));
        gridGen = s_treesGen;
    }
    const int x0 = int(std::floor((x - gap) / kCell)), x1 = int(std::floor((x + gap) / kCell));
    const int z0 = int(std::floor((z - gap) / kCell)), z1 = int(std::floor((z + gap) / kCell));
    for (int cz = z0; cz <= z1; cz++)
        for (int cx = x0; cx <= x1; cx++) {
            const auto g = grid.find(key(cx, cz));
            if (g == grid.end()) continue;
            for (const u32 i : g->second) {
                const Tree& t = s_trees[i];
                if ((t.x - x) * (t.x - x) + (t.z - z) * (t.z - z) < gap * gap) return false;
            }
        }
    return true;
}
}  // namespace

int load(const nlohmann::json& list, std::string& why) {
    size_t games = 0, sprites = 0;
    s_trees.clear();
    s_canopy = {};
    s_area.clear();
    s_layers.clear();
    if (!list.is_array()) return 0;
    s_dirty = !list.empty();  // (a level with no trees leaves the game's list alone)
    for (const auto& j : list) {
        if (!j.is_object()) continue;
        if (j.value("forest", false)) {  // the forest area's entry: {layers = [...]} (the first form: one layer, itself)
            const auto readLayer = [](const nlohmann::json& e) {
                if (!e.is_object() || s_layers.size() >= kMaxLayers) return;
                Layer l;
                Forest& f = l.f;
                if (e.contains("models") && e["models"].is_array())
                    for (const auto& m : e["models"])
                        if (m.is_string()) f.models.push_back(lower(m.get<std::string>()));
                f.gap = std::clamp(e.value("gap", f.gap), 8.f, 1000.f);
                f.density = std::clamp(e.value("density", f.density), 0.f, 1.f);
                f.height = std::clamp(e.value("height", f.height), kSizeMin, kSpriteSizeMax);
                f.width = std::clamp(e.value("width", f.width), kSizeMin, kSpriteSizeMax);
                f.variety = std::clamp(e.value("variety", f.variety), 0.f, 0.9f);
                f.margin = std::clamp(e.value("margin", f.margin), 0.f, 1000.f);
                f.seed = e.value("seed", f.seed);
                readRuns(e, l.cells);
                s_layers.push_back(std::move(l));
            };
            if (j.contains("layers") && j["layers"].is_array())
                for (const auto& e : j["layers"]) readLayer(e);
            else
                readLayer(j);
            continue;
        }
        if (j.value("canopy", false)) {  // the canopy entry
            s_canopy.on = true;
            s_canopy.model = lower(j.value("model", s_canopy.model));
            s_canopy.above = j.value("above", kCanopyEverywhere);
            s_canopy.height = std::max(0.f, j.value("height", 0.f));
            readRuns(j, s_area);
            continue;
        }
        Tree t;
        t.model = lower(j.value("model", std::string("gfxyavintree1")));
        t.x = j.value("x", 0.f), t.y = j.value("y", 0.f), t.z = j.value("z", 0.f), t.yaw = j.value("yaw", 0.f);
        t.ground = j.value("ground", true);
        t.height = std::clamp(j.value("height", 1.f), kSizeMin, sizeMax(t.model));
        t.width = std::clamp(j.value("width", 1.f), kSizeMin, sizeMax(t.model));
        if (t.model.empty() || t.model.size() > kNameMax) {
            why = "a tree with a bad model name was left out";
            continue;
        }
        if (!roomFor(t.model, games, sprites)) continue;
        s_trees.push_back(std::move(t));
    }
    s_treesGen++;
    return int(s_trees.size());
}

const std::vector<Sprite>& sprites() { return s_sprites; }

bool trunkSweep(const float p0[3], const float d[3], double radius, double before, double& dist, float point[3], float normal[3]) {
    if (s_trunks.empty() || !(before > 0) || !std::isfinite(before)) return false;
    const double ax = p0[0], ay = p0[1], az = p0[2], dx = d[0], dy = d[1], dz = d[2];
    if (!std::isfinite(ax + ay + az + dx + dy + dz)) return false;
    const double rr = std::isfinite(radius) && radius > 0 ? radius : 0;
    const double grow = rr + s_trunkReach;
    const double bx = ax + dx * before, bz = az + dz * before;
    const int x0 = int(std::floor((std::min(ax, bx) - grow) / kTrunkCell)), x1 = int(std::floor((std::max(ax, bx) + grow) / kTrunkCell));
    const int z0 = int(std::floor((std::min(az, bz) - grow) / kTrunkCell)), z1 = int(std::floor((std::max(az, bz) + grow) / kTrunkCell));
    if (double(x1 - x0 + 1) * double(z1 - z0 + 1) > 4096) return false;  // (a very long sweep: not a craft or a shot)
    double best = before;
    int found = -1;
    double hx = 0, hz = 0;
    const double A = dx * dx + dz * dz;  // (across: the trunks are upright)
    for (int cz = z0; cz <= z1; cz++)
        for (int cx = x0; cx <= x1; cx++) {
            const auto g = s_trunkGrid.find(cellKey(cx, cz));
            if (g == s_trunkGrid.end()) continue;
            for (const u32 i : g->second) {
                const Trunk& t = s_trunks[i];
                const double R = t.r + rr, mx = ax - t.x, mz = az - t.z;
                const double C = mx * mx + mz * mz - R * R;
                double s;
                if (C <= 0) s = 0;  // (starts inside it)
                else {
                    const double B = mx * dx + mz * dz;
                    if (A < 1e-12 || B >= 0) continue;
                    const double disc = B * B - A * C;
                    if (disc < 0) continue;
                    s = (-B - std::sqrt(disc)) / A;
                }
                if (s >= best) continue;
                const double y = ay + dy * s;
                if (y < t.y0 - rr || y > t.y1 + rr) continue;
                best = s, found = int(i), hx = ax + dx * s - t.x, hz = az + dz * s - t.z;
            }
        }
    if (found < 0) return false;
    const double hl = std::sqrt(hx * hx + hz * hz);
    const double nx = hl > 1e-9 ? hx / hl : -dx, nz = hl > 1e-9 ? hz / hl : -dz;
    const double nl = std::sqrt(nx * nx + nz * nz);
    normal[0] = float(nl > 1e-9 ? nx / nl : 0), normal[1] = nl > 1e-9 ? 0.f : 1.f, normal[2] = float(nl > 1e-9 ? nz / nl : 0);
    // (the contact point: on the trunk's skin, the sweep's sphere touching it)
    point[0] = float(ax + dx * best - normal[0] * rr), point[1] = float(ay + dy * best), point[2] = float(az + dz * best - normal[2] * rr);
    dist = best;
    return true;
}
bool isSprite(const std::string& model) { return wmodels::exists(model); }

void clear() {
    s_trees.clear();
    s_sprites.clear();
    s_trunks.clear(), s_trunkGrid.clear(), s_trunkReach = 0;
    s_treesGen++;
    s_canopy = {};
    s_area.clear();
    s_layers.clear(), s_forestTrees = 0, s_forestFull = false;
    s_canopyFilter = false;
    s_dirty = false;  // (the game frees its list at LevelUnload)
}

// ---- the level editor's TREE BRUSH (trees.h) ----
namespace {
std::unordered_set<u64>* cellsOf(int layer) {
    if (layer == 0) return &s_area;
    Layer* l = layerOf(layer);
    return l ? &l->cells : nullptr;
}
// the wall area grew: the canopy on, lying on the raised ground (0.01: not lifted to the trees' own top)
void wallsOn() {
    s_canopy.on = true;
    s_canopy.height = 0.01f;
}
}  // namespace

int forestLayerFor(const std::vector<std::string>& models, float gap, float density, float height, float variety, float margin) {
    Forest f;
    for (const std::string& m : models)
        if (isSprite(lower(m))) f.models.push_back(lower(m));
    if (f.models.empty()) return 0;
    f.gap = std::clamp(gap, 8.f, 1000.f), f.density = std::clamp(density, 0.f, 1.f);
    f.height = f.width = std::clamp(height, kSizeMin, kSpriteSizeMax);
    f.variety = std::clamp(variety, 0.f, 0.9f), f.margin = std::clamp(margin, 0.f, 1000.f);
    for (size_t i = 0; i < s_layers.size(); i++) {
        Forest g = s_layers[i].f;
        g.seed = f.seed;
        if (g == f) return int(i) + 1;
    }
    for (size_t i = 0; i < s_layers.size(); i++)  // (an empty layer: taken over, its seed kept)
        if (s_layers[i].cells.empty()) {
            f.seed = s_layers[i].f.seed;
            s_layers[i].f = std::move(f);
            return int(i) + 1;
        }
    if (s_layers.size() >= kMaxLayers) return 0;
    f.seed = u32(s_layers.size() + 1) * 7919u;
    s_layers.push_back({f, {}, 0});
    return int(s_layers.size());
}

std::vector<int> layersGrowing(const std::vector<std::string>& models) {
    std::vector<std::string> want;
    for (const std::string& m : models) want.push_back(lower(m));
    std::sort(want.begin(), want.end());
    std::vector<int> out;
    for (size_t i = 0; i < s_layers.size(); i++) {
        std::vector<std::string> have = s_layers[i].f.models;
        std::sort(have.begin(), have.end());
        if (have == want) out.push_back(int(i) + 1);
    }
    return out;
}

void editCircle(int layer, bool add, float x, float z, float r, Edits& out) {
    std::unordered_set<u64>* cells = cellsOf(layer);
    if (!cells || !(r > 0) || r > 20000 || (add && ::rt::level::currentId().empty())) return;
    const size_t before = out.cells.size();
    const int x0 = cellOf(x - r), x1 = cellOf(x + r), z0 = cellOf(z - r), z1 = cellOf(z + r);
    for (int cz = z0; cz <= z1; cz++)
        for (int cx = x0; cx <= x1; cx++) {
            const double mx = (cx + 0.5) * kAreaCell - x, mz = (cz + 0.5) * kAreaCell - z;
            if (mx * mx + mz * mz > double(r) * r) continue;
            const u64 k = cellKey(cx, cz);
            if (add ? cells->size() < kMaxAreaCells && cells->insert(k).second : cells->erase(k) != 0)
                out.cells.push_back({layer, k, add});
        }
    if (out.cells.size() == before) return;
    if (layer == 0 && add) wallsOn();
    s_dirty = true;
}

int fillBox(int layer, float x0, float z0, float x1, float z1, Edits& out) {
    std::unordered_set<u64>* cells = cellsOf(layer);
    if (!cells || !std::isfinite(x0 + z0 + x1 + z1) || ::rt::level::currentId().empty()) return 0;
    const int cx0 = cellOf(std::min(x0, x1)), cx1 = cellOf(std::max(x0, x1)), cz0 = cellOf(std::min(z0, z1)), cz1 = cellOf(std::max(z0, z1));
    if (double(cx1 - cx0 + 1) * double(cz1 - cz0 + 1) > double(kMaxAreaCells)) return -1;
    int n = 0;
    for (int cz = cz0; cz <= cz1; cz++)
        for (int cx = cx0; cx <= cx1; cx++)
            if (cells->insert(cellKey(cx, cz)).second) out.cells.push_back({layer, cellKey(cx, cz), true}), n++;
    if (n) {
        if (layer == 0) wallsOn();
        s_dirty = true;
    }
    return n;
}

void removePlaced(float x, float z, float r, Edits& out) {
    const size_t before = s_trees.size();
    std::erase_if(s_trees, [&](const Tree& t) {
        if ((t.x - x) * (t.x - x) + (t.z - z) * (t.z - z) > r * r) return false;
        out.removed.push_back(t);
        return true;
    });
    if (s_trees.size() != before) s_dirty = true, s_treesGen++;
}

int autoWall(int depth, int minCells, Edits& out) {
    const std::unordered_set<u64> was = s_area;
    const std::vector<WallBox> boxes = forestWall(std::clamp(depth, 1, 200), std::clamp(minCells, 1, int(kMaxAreaCells)));
    for (const u64 k : s_area)
        if (!was.count(k)) out.cells.push_back({0, k, true});
    if (!boxes.empty()) wallsOn(), s_dirty = true;
    return int(boxes.size());
}

void clearAll(Edits& out) {
    for (const u64 k : s_area) out.cells.push_back({0, k, false});
    for (size_t i = 0; i < s_layers.size(); i++)
        for (const u64 k : s_layers[i].cells) out.cells.push_back({int(i) + 1, k, false});
    out.removed.insert(out.removed.end(), s_trees.begin(), s_trees.end());
    s_area.clear();
    for (Layer& l : s_layers) l.cells.clear();
    s_trees.clear();
    s_dirty = true, s_treesGen++;
}

void undoEdits(const Edits& e, bool redo) {
    const auto apply = [](const CellEdit& c, bool add) {
        if (std::unordered_set<u64>* cells = cellsOf(c.layer)) add ? (void)cells->insert(c.cell) : (void)cells->erase(c.cell);
    };
    if (redo) {
        for (const CellEdit& c : e.cells) apply(c, c.added);
        for (const Tree& t : e.removed)
            std::erase_if(s_trees, [&](const Tree& o) { return o.model == t.model && o.x == t.x && o.z == t.z; });
    } else {
        for (auto it = e.cells.rbegin(); it != e.cells.rend(); ++it) apply(*it, !it->added);
        s_trees.insert(s_trees.end(), e.removed.begin(), e.removed.end());
    }
    if (!s_area.empty()) wallsOn();
    s_dirty = true, s_treesGen++;
}

bool wallCell(int cx, int cz) { return s_area.count(cellKey(cx, cz)) != 0; }

float tallestForest() {
    float best = 0;
    for (const Layer& l : s_layers) {
        if (l.cells.empty()) continue;
        float sum = 0;
        int n = 0;
        for (const std::string& m : l.f.models)
            if (const float top = spriteTop(m); top > 0) sum += top, n++;
        if (n) best = std::max(best, sum / float(n) * l.f.height);
    }
    return best;
}

bool layerLook(int id, float& gap, float& density, float& height) {
    const Layer* l = layerOf(id);
    if (!l || l->cells.empty()) return false;
    gap = l->f.gap, density = l->f.density, height = l->f.height;
    return true;
}

bool setLayerLook(int id, float gap, float density, float height) {
    Layer* l = layerOf(id);
    if (!l) return false;
    Forest f = l->f;
    f.gap = std::clamp(gap, 8.f, 1000.f), f.density = std::clamp(density, 0.f, 1.f);
    f.height = f.width = std::clamp(height, kSizeMin, kSpriteSizeMax);
    if (f == l->f) return true;
    l->f = std::move(f);
    if (!l->cells.empty()) s_dirty = true;
    return true;
}

float spriteTopOf(const std::string& model) { return spriteTop(lower(model)); }

std::vector<std::string> spriteModelNames() {
    std::vector<std::string> out;
    for (const std::string& name : wmodels::names())
        if (name.rfind("sprite_", 0) == 0) out.push_back(name);
    return out;
}

Totals totals() {
    Totals t;
    t.placed = s_trees.size(), t.forestCells = forestCells(), t.forestTrees = s_forestTrees, t.wallCells = s_area.size();
    t.spriteLimit = kMaxSprites, t.full = s_forestFull;
    return t;
}

bool pointerGround(Ctx& c, double out[3]) {
    double eye[3], dir[3];
    if (!::rt::cam::pointerRay(eye, dir)) return false;
    double y = 0;
    bool anyGround = false;
    auto under = [&](double d) {
        if (!::rt::worldspawn::groundHeight(c, eye[0] + dir[0] * d, eye[2] + dir[2] * d, y)) return false;
        anyGround = true;
        return eye[1] + dir[1] * d <= y;
    };
    double hit = -1;
    for (double d = 10.0, prev = 0.0; d <= 20000.0; prev = d, d += std::max(10.0, d * 0.02)) {
        if (under(d)) {
            double lo = prev, hi = d;
            for (int i = 0; i < 16 && hi - lo > 0.5; i++) (under((lo + hi) * 0.5) ? hi : lo) = (lo + hi) * 0.5;
            hit = hi;
            break;
        }
    }
    if (hit < 0 && !anyGround && dir[1] < -1e-6) hit = -eye[1] / dir[1];  // (no heightmap at all: y = 0)
    if (hit < 0) return false;
    for (int i = 0; i < 3; i++) out[i] = eye[i] + dir[i] * hit;
    return true;
}

void frame(Ctx& c, bool inMission) {
    const bool custom = !::rt::level::currentId().empty() && !::rt::level::loading();
    if (custom && inMission && pk32(kManagerSlot)) {  // (FOREST TINT moved: built again with the new colours)
        float f[3];
        terrain::forestTintFactor(f);
        if (std::abs(f[0] - s_tintSeen[0]) + std::abs(f[1] - s_tintSeen[1]) + std::abs(f[2] - s_tintSeen[2]) > 0.01f) {
            for (int k = 0; k < 3; k++) s_tintSeen[k] = f[k];
            s_dirty = true;
        }
    }
    if (!s_dirty || !inMission || !custom) return;  // custom levels only, once running
    buildSprites(c);  // (ours: no disc index needed)
    bool anyGame = s_canopy.on;
    for (const Tree& t : s_trees) anyGame = anyGame || !isSprite(t.model);
    if (anyGame && !assets::indexReady()) return assets::startIndex();  // (the disc index finds the models)
    s_dirty = false;
    rebuild(c);
}

void canopyPlaced(u32 manager, u32 index) {
    if (!s_canopyFilter || pk32(kManagerSlot) != manager) return;
    const u32 items = pk32(manager + 0x18);
    if (!guestPtr(items)) return;
    const u32 it = items + index * 0x1C;
    auto rd8 = [](u32 a) { return u8(peekGuest32(a & ~3u) >> (24 - 8 * (a & 3))); };
    if (!rd8(it + 0x17)) return;  // (the game hid it: no ground there)
    if (!inArea(bflt(pk32(it)), bflt(pk32(it + 8)))) return wr8(it + 0x17, 0);  // outside the painted area: none
    if (float f[3]; terrain::forestTintFactor(f)) tintItem(it, f);
    const float size = rd8(it + 0x15) / 128.f;  // (the item's own random size)
    const float lift = std::max(0.f, s_canopyLift - s_canopyTop * size);
    wr32(it + 4, fbits(bflt(pk32(it + 4)) + lift));
}

void canopyDraw(bool begin) {
    // the canopy items' fade (GroundPropsDrawItems: alpha = 200 x (depth + range) / range, range 0x80098F78 = 1000 x
    // ground_prop_distance; 200 at 0x80098F74 is also their LOD step): a painted canopy is the forest's roof, so it
    // starts opaque (255) and fades over 1.5 x the range (the grid only reaches ~30 cells, about 900, round the camera)
    constexpr gaddr::GameAddr kNear{0x80098F78u}, kCanopyAlpha{0x80098F74u};
    static u32 nearWas = 0, alphaWas = 0;
    static bool on = false;
    if (begin) {
        if (on || !s_canopyFilter || !pk32(kManagerSlot) || ::rt::level::currentId().empty() || ::rt::level::loading()) return;
        on = true;
        nearWas = pk32(kNear), alphaWas = pk32(kCanopyAlpha);
        wr32(kNear, fbits(bflt(nearWas) * 1.5f));
        wr32(kCanopyAlpha, fbits(255.f));
    } else if (on) {
        on = false;
        wr32(kNear, nearWas), wr32(kCanopyAlpha, alphaWas);
    }
}

void depthWindow(bool open) {
    static bool s_open = false;
    if (open && (::rt::level::currentId().empty() || ::rt::level::loading())) return;  // (custom levels only)
    if (open == s_open) return;
    s_open = open;
    wr8(0xCC008000, 0x61);  // a BP marker in the game's stream (as sky.cpp's)
    wr32(0xCC008000, 0x7E000000u | gfx::kDepthWriteMagic | (open ? 0u : 1u));
}

void bind(sol::state& lua) {
    sol::table t = lua.create_named_table("trees");
    auto custom = [] { return !::rt::level::currentId().empty() || ::rt::level::loading(); };

    // trees.add{model = "gfxyavintree1", x, z, y, yaw = 0, ground = true}: index, or nil and why
    t["add"] = [custom](sol::table spec) -> std::tuple<sol::optional<int>, std::string> {
        if (!custom()) return {sol::nullopt, "custom levels only"};
        Tree tr;
        std::string why;
        if (!treeFrom(spec, tr, why)) return {sol::nullopt, why};
        size_t games, sprites;
        counts(games, sprites);
        if (!roomFor(tr.model, games, sprites))
            return {sol::nullopt, isSprite(tr.model) ? "too many sprite trees (" + std::to_string(kMaxSprites) + ")"
                                                     : "too many trees (" + std::to_string(kMaxTrees) + ")"};
        s_trees.push_back(std::move(tr));
        s_dirty = true, s_treesGen++;
        return {int(s_trees.size()), ""};
    };
    // trees.add_many({spec, ...}): how many were added
    t["add_many"] = [custom](sol::table list) -> int {
        if (!custom()) return 0;
        int n = 0;
        size_t games, sprites;
        counts(games, sprites);
        for (size_t i = 1; i <= list.size(); i++) {
            const sol::optional<sol::table> spec = list[i];
            Tree tr;
            std::string why;
            if (spec && treeFrom(*spec, tr, why) && roomFor(tr.model, games, sprites)) s_trees.push_back(std::move(tr)), n++;
        }
        if (n) s_dirty = true, s_treesGen++;
        return n;
    };
    // trees.remove(index): true when there was one
    t["remove"] = [](int i) {
        if (i < 1 || size_t(i) > s_trees.size()) return false;
        s_trees.erase(s_trees.begin() + (i - 1));
        s_dirty = true, s_treesGen++;
        return true;
    };
    // trees.remove_near(x, z, radius): how many went
    t["remove_near"] = [](double x, double z, double r) {
        const size_t before = s_trees.size();
        std::erase_if(s_trees, [&](const Tree& tr) { return (tr.x - x) * (tr.x - x) + (tr.z - z) * (tr.z - z) <= r * r; });
        if (s_trees.size() != before) s_dirty = true, s_treesGen++;
        return int(before - s_trees.size());
    };
    t["clear"] = [] {
        if (!s_trees.empty()) s_dirty = true;
        s_trees.clear();
        s_treesGen++;
    };
    // trees.free(x, z, gap): true when no tree stands within gap of x, z (fast: the brush asks thousands of times)
    t["free"] = [](double x, double z, double gap) { return freeAt(float(x), float(z), float(gap)); };
    t["count"] = [] { return int(s_trees.size()); };
    // trees.get_limits(): {trees = 8000, sprites = 150000, tree_count, sprite_count, forest_count}: the most game trees and
    // sprite trees a level holds, and how many it has now (add / add_many skip a tree once its kind is full; the forest
    // area's trees, forest_count, take the sprite room the placed ones leave)
    t["get_limits"] = [](sol::this_state ts) {
        size_t games, sprites;
        counts(games, sprites);
        sol::state_view l(ts);
        return l.create_table_with("trees", int(kMaxTrees), "sprites", int(kMaxSprites), "tree_count", int(games),
                                   "sprite_count", int(sprites), "forest_count", int(s_forestTrees));
    };
    // trees.list(): {{index, model, x, y, z, yaw, ground}, ...}
    t["list"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table out = l.create_table();
        for (size_t i = 0; i < s_trees.size(); i++) out[i + 1] = treeTable(l, s_trees[i], i);
        return out;
    };
    // trees.near(x, z, radius): the trees there, as trees.list
    t["near"] = [](sol::this_state ts, double x, double z, double r) {
        sol::state_view l(ts);
        sol::table out = l.create_table();
        int n = 1;
        for (size_t i = 0; i < s_trees.size(); i++) {
            const Tree& tr = s_trees[i];
            if ((tr.x - x) * (tr.x - x) + (tr.z - z) * (tr.z - z) <= r * r) out[n++] = treeTable(l, tr, i);
        }
        return out;
    };
    // trees.models(): the tree models the editor offers (Yavin's three)
    t["models"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        return l.create_table_with(1, "gfxyavintree1", 2, "gfxyavintree2", 3, "gfxyavintree3");
    };
    // trees.sprite_models(): the sprite trees there are ({{name, group, top}, ...}, sorted): every .glb model
    // named sprite_<group>_<n> (tools\sprite_trees makes them; leveleditor\models\, objects\models\, a mod's, the
    // level's). top: its card's height (m, at size 1). trees.add{model = name, ...} plants one.
    t["sprite_models"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table out = l.create_table();
        int n = 1;
        for (const std::string& name : wmodels::names()) {
            if (name.rfind("sprite_", 0) != 0) continue;
            std::string group = name.substr(7);
            if (const size_t u = group.find_last_of('_'); u != std::string::npos && u + 1 < group.size() &&
                group.find_first_not_of("0123456789", u + 1) == std::string::npos)
                group = group.substr(0, u);
            sol::table r = l.create_table();
            r["name"] = name, r["group"] = group;
            if (const float top = spriteTop(name); top > 0) r["top"] = top;
            out[n++] = r;
        }
        return out;
    };
    // trees.rebuild(): build the game's list again next frame (it does after every change anyway)
    t["rebuild"] = [] { s_dirty = true; };
    // trees.set_canopy{model = "gfxyavintreetop1", above = -100000, height = 0} / trees.set_canopy(false): Yavin's carpet
    // of tree tops around the camera (out to ~1000), only where the ground is higher than `above`; with a painted area
    // (canopy_paint) only there, its top `height` over the ground (0: the trees' own top)
    t["set_canopy"] = [custom](sol::object o) -> std::tuple<bool, std::string> {
        if (!custom()) return {false, "custom levels only"};
        if (o.is<bool>() && !o.as<bool>()) {
            if (s_canopy.on) s_canopy.on = false, s_dirty = true;
            return {true, ""};
        }
        Canopy c = s_canopy;
        c.on = true;
        if (o.is<sol::table>()) {
            sol::table d = o.as<sol::table>();
            c.model = lower(d.get_or<std::string>("model", c.model));
            c.above = float(d.get_or("above", double(c.above)));
            c.height = float(std::clamp(d.get_or("height", double(c.height)), 0.0, 2000.0));
        }
        if (c.model.empty() || c.model.size() > kNameMax || !std::isfinite(c.above) || !std::isfinite(c.height))
            return {false, "bad canopy"};
        s_canopy = c, s_dirty = true;
        return {true, ""};
    };
    // trees.get_canopy(): {model, above, height, cells (the painted area's)}, or nil when off
    t["get_canopy"] = [](sol::this_state ts) -> sol::object {
        if (!s_canopy.on) return sol::nil;
        sol::state_view l(ts);
        sol::table r = l.create_table();
        r["model"] = s_canopy.model, r["above"] = s_canopy.above, r["height"] = s_canopy.height;
        r["cells"] = int(s_area.size());
        return r;
    };
    // trees.canopy_paint(x, z, radius) / trees.canopy_erase(x, z, radius): adds the cells (64 units) in the circle to the
    // canopy's area (turning the canopy on) / takes them away; how many changed
    t["canopy_paint"] = [custom](double x, double z, double r) {
        if (!custom() || !(r > 0) || r > 20000) return 0;
        int n = 0;
        const int x0 = cellOf(float(x - r)), x1 = cellOf(float(x + r)), z0 = cellOf(float(z - r)), z1 = cellOf(float(z + r));
        for (int cz = z0; cz <= z1; cz++)
            for (int cx = x0; cx <= x1 && s_area.size() < kMaxAreaCells; cx++) {
                const double mx = (cx + 0.5) * kAreaCell - x, mz = (cz + 0.5) * kAreaCell - z;
                if (mx * mx + mz * mz <= r * r) n += s_area.insert(cellKey(cx, cz)).second;
            }
        if (n) s_canopy.on = true, s_dirty = true;
        return n;
    };
    t["canopy_erase"] = [](double x, double z, double r) {
        if (!(r > 0) || r > 20000) return 0;
        int n = 0;
        const int x0 = cellOf(float(x - r)), x1 = cellOf(float(x + r)), z0 = cellOf(float(z - r)), z1 = cellOf(float(z + r));
        for (int cz = z0; cz <= z1; cz++)
            for (int cx = x0; cx <= x1; cx++) {
                const double mx = (cx + 0.5) * kAreaCell - x, mz = (cz + 0.5) * kAreaCell - z;
                if (mx * mx + mz * mz <= r * r) n += int(s_area.erase(cellKey(cx, cz)));
            }
        if (n) s_dirty = true;
        return n;
    };
    // trees.canopy_clear(): no painted area (the canopy stays on, over all the ground, until set_canopy(false))
    t["canopy_clear"] = [] {
        if (!s_area.empty()) s_area.clear(), s_dirty = true;
    };
    // trees.in_canopy(x, z): inside the painted area
    t["in_canopy"] = [](double x, double z) { return inArea(float(x), float(z)); };
    // trees.canopy_edge(x, z, reach): {{x, z}, ...} the middles of the area's cells within reach that touch a cell outside
    // it (the editor lines them with trees)
    t["canopy_edge"] = [](sol::this_state ts, double x, double z, double reach) {
        sol::state_view l(ts);
        sol::table out = l.create_table();
        if (!(reach > 0) || reach > 30000) return out;
        int n = 1;
        const int x0 = cellOf(float(x - reach)), x1 = cellOf(float(x + reach)), z0 = cellOf(float(z - reach)), z1 = cellOf(float(z + reach));
        for (int cz = z0; cz <= z1; cz++)
            for (int cx = x0; cx <= x1; cx++) {
                if (!s_area.count(cellKey(cx, cz))) continue;
                if (s_area.count(cellKey(cx + 1, cz)) && s_area.count(cellKey(cx - 1, cz)) && s_area.count(cellKey(cx, cz + 1)) &&
                    s_area.count(cellKey(cx, cz - 1)))
                    continue;
                const double mx = (cx + 0.5) * kAreaCell, mz = (cz + 0.5) * kAreaCell;
                if ((mx - x) * (mx - x) + (mz - z) * (mz - z) > reach * reach) continue;
                out[n++] = l.create_table_with("x", mx, "z", mz);
            }
        return out;
    };
    // The forest area (growForest), in layers (ids from 1, trees.forest_layer): trees.forest_paint(x, z, radius, id) /
    // trees.forest_fill(x0, z0, x1, z1, id) add the cells (64 units) in the circle / box to layer `id`;
    // trees.forest_erase(x, z, radius[, id]) takes them out of that layer (none: every layer); how many changed
    t["forest_paint"] = [custom](double x, double z, double r, int id) {
        Layer* l = layerOf(id);
        if (!custom() || !l || !(r > 0) || r > 20000) return 0;
        int n = 0;
        const int x0 = cellOf(float(x - r)), x1 = cellOf(float(x + r)), z0 = cellOf(float(z - r)), z1 = cellOf(float(z + r));
        for (int cz = z0; cz <= z1; cz++)
            for (int cx = x0; cx <= x1 && l->cells.size() < kMaxAreaCells; cx++) {
                const double mx = (cx + 0.5) * kAreaCell - x, mz = (cz + 0.5) * kAreaCell - z;
                if (mx * mx + mz * mz <= r * r) n += l->cells.insert(cellKey(cx, cz)).second;
            }
        if (n) s_dirty = true;
        return n;
    };
    t["forest_erase"] = [](double x, double z, double r, sol::optional<int> id) {
        if (!(r > 0) || r > 20000 || (id && !layerOf(*id))) return 0;
        int n = 0;
        const int x0 = cellOf(float(x - r)), x1 = cellOf(float(x + r)), z0 = cellOf(float(z - r)), z1 = cellOf(float(z + r));
        for (size_t li = 0; li < s_layers.size(); li++) {
            if (id && int(li) + 1 != *id) continue;
            for (int cz = z0; cz <= z1; cz++)
                for (int cx = x0; cx <= x1; cx++) {
                    const double mx = (cx + 0.5) * kAreaCell - x, mz = (cz + 0.5) * kAreaCell - z;
                    if (mx * mx + mz * mz <= r * r) n += int(s_layers[li].cells.erase(cellKey(cx, cz)));
                }
        }
        if (n) s_dirty = true;
        return n;
    };
    t["forest_fill"] = [custom](double x0, double z0, double x1, double z1, int id) {
        Layer* l = layerOf(id);
        if (!custom() || !l || !std::isfinite(x0 + z0 + x1 + z1)) return 0;
        const int cx0 = cellOf(float(std::min(x0, x1))), cx1 = cellOf(float(std::max(x0, x1)));
        const int cz0 = cellOf(float(std::min(z0, z1))), cz1 = cellOf(float(std::max(z0, z1)));
        if (double(cx1 - cx0 + 1) * double(cz1 - cz0 + 1) > double(kMaxAreaCells)) return 0;  // (bigger than the cap)
        int n = 0;
        for (int cz = cz0; cz <= cz1; cz++)
            for (int cx = cx0; cx <= cx1; cx++) n += l->cells.insert(cellKey(cx, cz)).second;
        if (n) s_dirty = true;
        return n;
    };
    // trees.forest_clear([id]): that layer's cells gone (none: every layer, and the layers themselves)
    t["forest_clear"] = [](sol::optional<int> id) {
        if (id) {
            if (Layer* l = layerOf(*id); l && !l->cells.empty()) l->cells.clear(), s_dirty = true;
            return;
        }
        if (!s_layers.empty()) s_layers.clear(), s_dirty = true;
    };
    // trees.in_forest(x, z[, id]): inside that layer (none: any layer)
    t["in_forest"] = [](double x, double z, sol::optional<int> id) {
        const u64 k = cellKey(cellOf(float(x)), cellOf(float(z)));
        if (id) {
            const Layer* l = layerOf(*id);
            return l && l->cells.count(k) != 0;
        }
        return inForest(k);
    };
    // the settings of a table (any left out: as in `f`); false and why for a model that is no sprite tree
    const auto forestFrom = [](const sol::table& o, Forest& f, std::string& why) {
        if (const sol::optional<sol::table> ms = o["models"]) {
            f.models.clear();
            for (size_t i = 1; i <= ms->size(); i++)
                if (const sol::optional<std::string> m = (*ms)[i]) {
                    const std::string name = lower(*m);
                    if (!isSprite(name)) return why = "not a sprite tree model: " + name, false;
                    f.models.push_back(name);
                }
        }
        const auto num = [&](const char* k, float& v, float lo, float hi) {
            if (const sol::optional<double> d = o[k]; d && std::isfinite(*d)) v = float(std::clamp(*d, double(lo), double(hi)));
        };
        num("gap", f.gap, 8.f, 1000.f), num("density", f.density, 0.f, 1.f), num("height", f.height, kSizeMin, kSpriteSizeMax);
        num("width", f.width, kSizeMin, kSpriteSizeMax), num("variety", f.variety, 0.f, 0.9f), num("margin", f.margin, 0.f, 1000.f);
        if (const sol::optional<double> d = o["seed"]; d && std::isfinite(*d)) f.seed = u32(std::llround(*d));
        return true;
    };
    // trees.forest_layer{models = {"sprite_redwood_00", ...}, gap = 48, density = 0.85, height = 1, width = 1,
    // variety = 0, margin = 40, seed}: the id of the layer with just these settings (seed left out: any), else a new
    // one (32 at most; its seed its id); nil and why
    t["forest_layer"] = [forestFrom](sol::table o) -> std::tuple<sol::optional<int>, std::string> {
        Forest f;
        std::string why;
        if (!forestFrom(o, f, why)) return {sol::nullopt, why};
        if (f.models.empty()) return {sol::nullopt, "no models"};
        const bool anySeed = !o["seed"].valid();
        for (size_t i = 0; i < s_layers.size(); i++) {
            Forest g = s_layers[i].f;
            if (anySeed) g.seed = f.seed;
            if (g == f) return {int(i) + 1, ""};
        }
        if (s_layers.size() >= kMaxLayers) return {sol::nullopt, "too many forest layers (32)"};
        if (anySeed) f.seed = u32(s_layers.size() + 1) * 7919u;
        s_layers.push_back({f, {}, 0});
        return {int(s_layers.size()), ""};
    };
    // trees.set_forest(id, {models, gap, density, height, width, variety, margin, seed}): changes layer `id` (any left
    // out: as they are; its trees grow again); true, or false and why
    t["set_forest"] = [forestFrom](int id, sol::table o) -> std::tuple<bool, std::string> {
        Layer* l = layerOf(id);
        if (!l) return {false, "no forest layer " + std::to_string(id)};
        Forest f = l->f;
        std::string why;
        if (!forestFrom(o, f, why)) return {false, why};
        if (!(f == l->f) && !l->cells.empty()) s_dirty = true;
        l->f = std::move(f);
        return {true, ""};
    };
    // trees.get_forest(): {cells (in any layer), trees, full (the last build ran out of sprite tree room), layers =
    // {{id, models, gap, density, height, width, variety, margin, seed, cells, trees}, ...}}
    t["get_forest"] = [](sol::this_state ts) {
        sol::state_view l(ts);
        sol::table r = l.create_table(), ls = l.create_table();
        for (size_t i = 0; i < s_layers.size(); i++) {
            const Layer& y = s_layers[i];
            sol::table e = l.create_table(), ms = l.create_table();
            for (size_t k = 0; k < y.f.models.size(); k++) ms[k + 1] = y.f.models[k];
            e["id"] = int(i) + 1, e["models"] = ms, e["gap"] = y.f.gap, e["density"] = y.f.density, e["height"] = y.f.height;
            e["width"] = y.f.width, e["variety"] = y.f.variety, e["margin"] = y.f.margin, e["seed"] = y.f.seed;
            e["cells"] = int(y.cells.size()), e["trees"] = int(y.trees);
            ls[i + 1] = e;
        }
        r["layers"] = ls, r["cells"] = int(forestCells()), r["trees"] = int(s_forestTrees), r["full"] = s_forestFull;
        return r;
    };
    // trees.forest_wall{depth = 6, min_cells = 64}: the forest area's cells more than `depth` cells (64 units) from its
    // edge (a path, the area's border), in touching groups of at least `min_cells`, go into the canopy's area (the canopy
    // on); their trees stop growing (the editor raises the ground there: its AUTO-WALL). {{cells, x0, z0, x1, z1}, ...}
    // the groups' boxes (world units, largest first)
    t["forest_wall"] = [custom](sol::this_state ts, sol::optional<sol::table> o) {
        sol::state_view l(ts);
        sol::table out = l.create_table();
        if (!custom()) return out;
        const int depth = std::clamp(o ? o->get_or("depth", 6) : 6, 1, 200);
        const int minCells = std::clamp(o ? o->get_or("min_cells", 64) : 64, 1, int(kMaxAreaCells));
        const std::vector<WallBox> boxes = forestWall(depth, minCells);
        int n = 1;
        for (const WallBox& b : boxes)
            out[n++] = l.create_table_with("cells", b.cells, "x0", b.cx0 * kAreaCell, "z0", b.cz0 * kAreaCell, "x1",
                                           (b.cx1 + 1) * kAreaCell, "z1", (b.cz1 + 1) * kAreaCell);
        if (!boxes.empty()) s_canopy.on = true, s_dirty = true;
        return out;
    };
    // trees.pointer_ground(): {x, y, z} where the free camera's mouse pointer meets the ground (the level editor's
    // TREES brush), or nil (camera off, the pointer looks at the sky). As world.spawn at_pointer: along the ray until
    // under the ground, then halved down; no heightmap: the y = 0 plane
    t["pointer_ground"] = [](sol::this_state ts) -> sol::object {
        double p[3];
        if (!pointerGround(curCtx(), p)) return sol::nil;
        sol::state_view l(ts);
        sol::table r = l.create_table();
        r["x"] = p[0], r["y"] = p[1], r["z"] = p[2];
        r["held"] = ::rt::cam::pointerBusy();  // (a left press in the world still down, or a camera drag)
        return r;
    };
    // trees.set_size_all{height = 1, width = 1}: every tree that size (0.25 - 1.99; sprite trees to 10); how many
    t["set_size_all"] = [](sol::table d) {
        const double h = d.get_or("height", 1.0), w = d.get_or("width", 1.0);
        for (Tree& tr : s_trees)
            tr.height = float(std::clamp(h, double(kSizeMin), double(sizeMax(tr.model)))),
            tr.width = float(std::clamp(w, double(kSizeMin), double(sizeMax(tr.model))));
        if (!s_trees.empty()) s_dirty = true;
        return int(s_trees.size());
    };
    // trees.error(): why the last build failed ("" none)
    t["error"] = [] { return s_lastError; };
}

}  // namespace rt::trees

namespace rt {
// CanopyGridRow? 7FCA4CF4 (hooks.txt; manager r3, item index r4, the row's spot r5): places one canopy item round the
// camera. Then a custom level's canopy keeps to its trees (trees.cpp canopyPlaced).
void hle_CanopyGridRow(Ctx& c) {
    const u32 manager = c.r[3], index = c.r[4];
    gfn::CanopyGridRow_orig(c);
    trees::canopyPlaced(manager, index);
}
}  // namespace rt
