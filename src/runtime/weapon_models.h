// Custom weapon models (thread "Add custom weapons", 2026-12-08: an imploder.glb). M1: .glb files (glTF 2.0 binary,
// one file holds the mesh and its PNG textures) from objects\models\<name>.glb next to red_two.exe, a mod's
// objects\models\ and the custom level's objects\models\ (a file replaces one of the same name). M2: drawn by us through
// the GX stream (gx_bridge.cpp meshes: textured triangles, depth tested and written, sun-and-ambient shading worked out
// per vertex) at the projectile's own matrix, once per world pass; the game's own model is hidden (world_spawn
// setHidden). M3: a weapon file's "Model" (+ ModelScale, ModelRotate [x, y, z] degrees, Spin degrees / s round its flight
// line) puts it on that weapon's torpedoes, missiles and bombs (hardpoints.cpp: point weapons and WeaponSecondary).
// Model axes as Blender's glTF export writes them: +Y up, +Z forward (the way it flies), +X left; 1 unit = 1 m = 1 game
// unit. Read: meshes in the default scene with node transforms, POSITION / NORMAL / TEXCOORD_0, indices, material
// baseColorFactor and baseColorTexture (PNG, embedded or a file beside it). Not read: animations, skins, morph targets,
// other material maps (all logged once). Vertex colours (COLOR_0, e.g. the Rogue Blender add-ons' baked shading) are
// read: a part with them is drawn with them in place of our sun light. No NORMAL: flat normals (glTF's rule). Lit by
// the level's sun (one-sided); the normals also go to the lighting engine (gfx::MeshBatch::nrm). Game thread.
#pragma once
#include "ctx.h"
#include "objects.h"

#include <array>
#include <filesystem>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace rt::wmodels {
// The model files in use (objects.cpp, every time the object files are read): name -> path
void setFiles(const std::map<std::string, std::filesystem::path>& files);
bool exists(const std::string& name);
std::filesystem::path fileOf(const std::string& name);  // the model's .glb (empty: none)
// the model's top (largest POSITION y) read from the .glb's JSON only (cheap: no mesh or texture load); false: none
bool quickTop(const std::string& name, float& top);
std::vector<std::string> names();  // every model name there is (sorted; placed_models.cpp: world.model_files)
// A model's size (reads the file when first asked): model space, Y up; false (why) when it can't be read
struct Info {
    int triangles = 0, parts = 0, textures = 0;
    float radius = 0;            // round its origin
    float bottom = 0, top = 0;   // lowest / highest Y
};
bool info(const std::string& name, Info& out, std::string& why);
// A model file from outside the object folders (rs1_import.cpp: the RS1 crafts in <user folder>\imported\rs1\): kept
// when setFiles runs again; a model file of the same name in the object folders wins.
void addExternal(const std::string& name, const std::filesystem::path& path);
// A model's collision triangles (model_collision.cpp; reads the file when first asked): model space, 9 floats per
// triangle, by its settings file's Collision (model_settings.h): auto (default) = the parts under a glTF node named
// "collision..." / "..._col" / "..._collision" when it has any (those are never drawn; fromNode true), else a box round
// its visible parts; box = that box; mesh = the collision parts, else every visible triangle; none = null. Null too
// when there is no such model or it can't be read. The pointer changes when the file is read again (its file changed)
// or the mode changes. Game thread.
std::shared_ptr<const std::vector<float>> collision(const std::string& name, bool* fromNode = nullptr);
// Light and glow markers (model_settings.h): the model's objects (glTF nodes with a mesh) with the word "_light" /
// "_glow" in their name, first or last ("lamp_light", "wing_lights", "red_beacon_glow"; ".001" endings fine). Never
// drawn, no collision, left out of the box. pos = the middle of its triangles (model space); dir = the way a flat one
// faces (a triangle or plane: its winding's normal), 0 0 0 for any other shape (all round). lo / hi: the visible parts'
// box. False: no such model / unreadable. Game thread.
struct Marker {
    int kind = 1;  // 1 "_light", 2 "_glow"
    std::string name;
    float pos[3] = {0, 0, 0}, dir[3] = {0, 0, 0};
    float radius = 0;  // half its largest side (model units, node transforms applied)
};
bool markers(const std::string& name, std::vector<Marker>& out, float lo[3], float hi[3]);
// Draw `m`'s model on projectile `obj` (an object: matrix +0x84, position +0xA8, handle +0x14) until it is gone;
// hides the game's own model. Nothing when m names no model or the file can't be read (logged).
void attach(u32 obj, const objects::ModelRef& m);
// Effect models (sonic_mine.cpp: Rebel Strike's shockwave ring, pillar, columns and glows, "rs:SFXShockWave" ...):
// drawn every world pass from now on, until the next setFx, after the solid models; unlit (the model's texture and
// colour x rgba, 0..1 each), alpha blended (add: added on top), depth tested but not written. A model that can't be
// read is left out (logged once).
struct Fx {
    std::string model;
    float m[9] = {};  // model space -> world (3 x 3, row major: world = m x v + pos)
    float pos[3] = {};
    float rgba[4] = {1, 1, 1, 1};
    bool add = false;
    float face = 0;  // > 0: m is the view's right / up / back rows x face (a camera-facing quad), turned by turn radians
    float turn = 0;
};
void setFx(std::vector<Fx> list);
// Once per world pass (hle_game.cpp hle_SprayParticlesDraw, after the game's models), twice: effects false = the
// attached models, the level's placed models (placed_models.cpp) and the sprite trees, before the lighting engine's
// marker so its lights and sun shadows fall on them as on the game's own; effects true = the effect models, after it
// (unlit)
void draw(bool effects);
// A model's visible triangles as read for drawing, one part per glTF primitive (node transforms applied, normals unit
// length, uvs 0 where it has none): native_model.cpp's input (pause_emblem.cpp). False + why: no such model / unreadable.
struct MeshPart {
    std::string material;  // the glTF material's name
    std::vector<float> pos, nrm, uv;  // 3, 3, 2 floats a vertex
    std::vector<u32> idx;             // triangles
};
bool meshParts(const std::string& name, std::vector<MeshPart>& out, std::string& why);
void clear();
// level::frame, every frame: the level shown (-1 none). On a change the models' triangles kept on the GPU are freed
// (gfx::residentFreeAll; the next draw uploads them again)
void levelChanged(int level);
// The player craft's skin (thread "RS1 craft swap mod", 2026-12-08): `m`'s model drawn at craft (the player's, [kPlayer])
// with ModelRef scale / rotate / offset, instead of the craft (hle_game.cpp hle_CraftDraw skips the craft's draw
// while playerSkinned). Not drawn in the cockpit view (the game's own draw runs there). Dropped by itself when the
// player's craft is another object (craft swap, respawn): put it on again. False when m names no model / unreadable.
// Same light as the projectiles: ambient 0.45 + 0.6 x sun (0.35, 0.8, 0.48), no fog, no engine glow / shadow.
// Parts of a glTF node named "foil+<deg>" / "foil-<deg>" turn round the model's Z axis (through the node's origin) by
// deg x how open an X-wing's S-foils are (+0xC4C: 1 open, 0 closed; any other craft: open); +deg lifts the +X side.
bool attachPlayer(u32 craft, const objects::ModelRef& m);
void detachPlayer();
bool playerSkinned(u32 craft);
int playerMuzzles(u32 craft);  // how many "_muzzle" markers that model has (0: none, or no model on); where: skinMuzzleAt

// Skins (custom entity models, 2026-12-16, API\research\custom-entity-models\PLAN.md "host + skin"): any game object
// (the host) wears a .glb, drawn at its matrix every world pass with the same light as the placed models; the host's own
// draw is skipped (worldspawn::setDrawSkipped: its sounds, update, collision, guns and hit box stay) unless hideHost is
// false. Dropped by itself when the object is gone; not drawn while it is hidden. Dead (flag +0 & 2, or its
// health +0xE4 down to 0: a Hoth turret stays as a smoking wreck) it shows its settings file's DeadModel ("": <name>_dead
// when there is one; "none" / no such model: nothing) and its muzzles stop.
// Parts (glTF node names, the word first or last, any case, as the markers'): "_base" (the body), "_head" (turns: yaw),
// "_barrel" (points: pitch; it rides its head when it sits under it), "_muzzle" (a spot only, not drawn: where a shot
// leaves, its +Z the shot's way). Each "_base" / "_head" / "_barrel" turns with its children round its own origin and
// axes: a turret host's "_head" yaw follows its turn +0x244, "_barrel" pitch its tilt +0x248; a walker's its head joints
// (setHostAim); unless setSkinPart set it.
// "_contrail", "_smoke" and "_secondary" (plurals fine) mark spots as "_muzzle" does: skinSpots, used by ship_parts.h.
struct SkinOpts {
    std::string model;
    double scale = 1, turn[3] = {0, 0, 0}, offset[3] = {0, 0, 0};  // as ModelRef: degrees x, y, z; m along its own axes
    bool hideHost = true;
};
// false + why: no such model / unreadable, not an object, too many (kMaxSkins)
bool setSkin(u32 obj, const SkinOpts& o, std::string& why);
void dropSkin(u32 obj);
bool skinOf(u32 obj, SkinOpts& out);  // false: none
// part: a node name or a part word ("head", "barrel", "base": every one of them); ypr null = the host's aim again.
// Radians: yaw +: toward the model's +X, pitch +: nose up, roll round its +Z. false + why: no skin / no such part
bool setSkinPart(u32 obj, const std::string& part, const float* ypr, std::string& why);
// its turn now (Lua's, else the host's); own: set by setSkinPart. false: no skin / no such part
bool skinPart(u32 obj, const std::string& part, float ypr[3], bool& own);
struct SkinNode {
    std::string name, kind;  // kind: base, head, barrel, muzzle, glow, light, contrail, smoke, secondary
    float pos[3] = {0, 0, 0}, dir[3] = {0, 0, 1};  // world, posed as drawn; dir: its +Z (a glow / light: the way it faces)
    float radius = 0;  // a glow / light: the marker's (Marker::radius, model units)
};
std::vector<SkinNode> skinNodes(u32 obj);
// Every skin's "_light" / "_glow" markers now (nodes as skinNodes gives them), and the player craft skin's (attachPlayer;
// not in the cockpit view), with its model's name and its world scale; none for a skin hidden or dead (its markers go
// out). model_damage.cpp lights them as a placed model's. Game thread
struct SkinLights {
    u32 obj = 0;
    std::string model;
    float scale = 1;
    std::vector<SkinNode> nodes;
};
std::vector<SkinLights> skinLights();
// The "_light" markers of the skin on obj (the player craft's too, in any view) in obj's own axes (right, up, forward), as
// a ship light takes them, with its model's name; empty: no skin, or none on it
SkinLights skinLamps(u32 obj);
// a node's place and direction from the world into obj's own axes (as obj stands now); false: obj has no place
bool toObjectAxes(u32 obj, SkinNode& n);
// The next "_muzzle" of obj's skin in turn (each call the next one): its world matrix as the game's shots take it, rows
// x, y, z (z = the shot's way, unit) then the place. false: no skin or no muzzles. hle AiGunAimFix (entity_skins.cpp).
bool skinMuzzle(u32 obj, float out[12]);
bool skinHasMuzzles(u32 obj);
// The muzzle skinMuzzle gives next (next = true) or gave last (false): its index, -1 no skin / no muzzles. skinMuzzleAt:
// muzzle i's matrix as skinMuzzle gives it, without moving on (the muzzle flash follows it: entity_skins.cpp); the player
// craft's model's too, in any view.
int skinMuzzleIndex(u32 obj, bool next);
bool skinMuzzleAt(u32 obj, int i, float out[12]);
// The other spots (ship_parts.cpp): a wingtip trail's, a gun's smoke's, a missile's / bomb's. skinSpots: each one's world
// matrix now, as skinMuzzle's; Muzzle: every "_muzzle", none taken. Empty: none, or the skin is dead / not seen.
enum class Spot { Contrail, Smoke, Secondary, Muzzle };
constexpr int kSpots = 3;  // (the kinds with a list of their own: all but Muzzle)
inline constexpr const char* kSpotWords[kSpots] = {"contrail", "smoke", "secondary"};
std::vector<std::array<float, 12>> skinSpots(u32 obj, Spot kind);
// Every object wearing a model now that is there to be seen, the player craft's too (attachPlayer; not in the cockpit)
struct Worn {
    u32 obj = 0;
    std::string model;
    float scale = 1;
};
std::vector<Worn> worn();
bool skinned(u32 obj);           // it wears a skin (no checks: a quick test for hooks)
u32 skinnedByHandle(u32 handle); // the live skinned object with this handle (+0x14), 0 none
// A host with a head of its own (a walker, walker.cpp hle JointAngleSet): its head's yaw (axis 0) or pitch (axis 1, +: up),
// radians, body-relative. The skin's "_head" turns by the yaw and its "_barrel" by the pitch, as a turret's do.
void setHostAim(u32 obj, int axis, float rad);
// PNG bytes -> RGBA8 rows (effects.cpp's own pictures); false: not a PNG it can read. Any thread
bool readPng(const u8* data, size_t size, std::vector<u8>& rgba, u32& w, u32& h);
}  // namespace rt::wmodels
