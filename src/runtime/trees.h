// Ground trees in custom levels, the game's own way (trees.cpp): Yavin's trees (or any level's ground-decoration
// models) drawn by the game's ground decoration system, with its LODs, tint and collision.
// level.json "trees": [{model, x, y, z, yaw, ground}], Lua trees.*. See API\LUA-API.md "Trees" and
// API\research\decode-1212\DECODE-1212.md item 58.
// Sprite trees (2026-12-15, thread "Make a 2D sprite tree generator"): a tree whose model is a .glb (weapon_models.h:
// objects\models\, leveleditor\models\ (the sprite_*.glb crossed cards from tools\sprite_trees), a mod's, the level's)
// is not the game's: it stays in the same list (saved, near, remove_near, the brush) but weapon_models.cpp draws it,
// batched (one draw per texture), cut-out alpha. Only its trunk is solid (trunkSweep); no LOD, no tint.
#pragma once
#include "ctx.h"
#include "lua_core.h"

#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace rt::trees {
// level.json: the list as saved / a level's list (built in the next frame once the level runs) / none (level end)
nlohmann::ordered_json toJson();
int load(const nlohmann::json& list, std::string& why);
void clear();
// Guest thread, once a frame (lua_update.cpp): builds the game's tree list again after a change.
void frame(Ctx& c, bool inMission);
// Round the game's tree draw (gfx_settings.cpp hle_GroundPropsDrawItems), game thread: in a custom level the trees
// write depth (gx_bridge.h kDepthWriteMagic), so a packed forest hides what stands behind it. Originals: as the game.
void depthWindow(bool open);
// Right round the game's draw call (gfx_settings.cpp hle_GroundPropsDrawItems): a painted canopy drawn opaque near the
// camera, fading further out (its fade and alpha constants for the call)
void canopyDraw(bool begin);
// After the game placed canopy item `index` (hle_CanopyGridRow): hidden unless a tree stands there, lifted to its top.
void canopyPlaced(u32 manager, u32 index);
// The Lua table trees (lua_core.cpp start).
void bind(sol::state& lua);
// The sprite trees to draw (weapon_models.cpp draw, game thread): sorted by model; world = m x v + pos (m: turn and
// size, row major); size = the larger of height and width (cull radius x this). Made again in frame() after a change.
struct Sprite {
    std::string model;
    float m[9];
    float pos[3];
    float size = 1;
    u8 thin = 0;  // 0..255 from its position (stable): a band drawing a share f of its trees draws those under 256 f
};
const std::vector<Sprite>& sprites();
// true when `model` names a .glb (a sprite tree, drawn by us) rather than a game model
bool isSprite(const std::string& model);
// Sprite trees' trunks are solid (2026-12-15 "trunk only"): a sphere of `radius` swept from p0 along the unit
// direction d, up to `before` (nearer than the game's own hit), against upright cylinders (the trunk: the tree's full
// height, radius ~2.2% of it x width). The nearest hit's distance, contact point and outward normal; false: none.
// Game thread (hle_CollisionSweep, model_collision.cpp).
bool trunkSweep(const float p0[3], const float d[3], double radius, double before, double& dist, float point[3], float normal[3]);

// ---- For the level editor's TREE BRUSH (editor/trees_brush.cpp), game thread ----
// A placed tree (level.json "trees" entries; trees.add): its model, place, turn (degrees) and size
struct PlacedTree {
    std::string model;
    float x = 0, y = 0, z = 0, yaw = 0;
    bool ground = true;           // y from the heightmap
    float height = 1, width = 1;  // (0.25 - 1.99; sprite trees to 10)
};
// The forest area's and the wall area's cells are squares of kCellSize
constexpr float kCellSize = 64.f;
// What a stroke changed, for UNDO / REDO: cells added to or taken out of forest layer `layer` (from 1) or the wall
// area (layer 0: the canopy's area, raised by the brush), and placed trees taken away
struct CellEdit {
    int layer;
    u64 cell;
    bool added;
};
struct Edits {
    std::vector<CellEdit> cells;
    std::vector<PlacedTree> removed;
    bool empty() const { return cells.empty() && removed.empty(); }
};
// the layer growing `models` with these settings (one there already, else an empty one reused, else a new one); 0: none
// left (32 layers)
int forestLayerFor(const std::vector<std::string>& models, float gap, float density, float height, float variety, float margin);
// the layers (ids) growing exactly these models, any settings
std::vector<int> layersGrowing(const std::vector<std::string>& models);
// the cells whose middles lie in the circle: added to layer `layer` (0: the wall area; it turns the canopy on, lying
// on the raised ground) / taken out of it
void editCircle(int layer, bool add, float x, float z, float r, Edits& out);
// the box's cells into layer `layer`; how many were added (-1: the box is bigger than the area may be)
int fillBox(int layer, float x0, float z0, float x1, float z1, Edits& out);
// the placed trees in the circle taken away
void removePlaced(float x, float z, float r, Edits& out);
// the forest's deep middles walled (trees.forest_wall); how many sections
int autoWall(int depth, int minCells, Edits& out);
// every placed tree, forest cell and wall cell taken away
void clearAll(Edits& out);
// a stroke taken back (redo false) or done again
void undoEdits(const Edits& e, bool redo);
bool wallCell(int cx, int cz);  // in the wall area
// a layer's spacing, density (0..1) and size (false: no such layer, or it has no cells) / changed (its trees grow again
// at once; width follows height; false: no such layer)
bool layerLook(int id, float& gap, float& density, float& height);
bool setLayerLook(int id, float gap, float density, float height);
// the tallest forest layer's tree top (its models' average card height x its height); 0: no forest
float tallestForest();
float spriteTopOf(const std::string& model);  // a sprite tree's card height at size 1 (0: unknown)
std::vector<std::string> spriteModelNames();   // the sprite_*.glb models there are
struct Totals {
    size_t placed = 0, forestCells = 0, forestTrees = 0, wallCells = 0, spriteLimit = 0;
    bool full = false;  // the last build ran out of sprite tree room
};
Totals totals();
// where the free camera's mouse pointer meets the ground (as world.spawn at_pointer; no heightmap: the y = 0 plane)
bool pointerGround(Ctx& c, double out[3]);
}  // namespace rt::trees
