// Effect files E1 (thread "Add custom weapons", 2026-12-06: every effect gets its own JSON file, so effects can be
// added or swapped; OBJECT-JSON.md section 16 "E1"). objects\effects\<name>.json (next to red_two.exe; mods'
// objects\effects\ and the custom level's objects\effects\ replace a file of the same name, whole) holds a list of
// timed layers, each one of the game's own effect calls:
//   { "Layers": [ { "Type": "fireball", "Size": 15, "SizeRandom": 20 }, { "Type": "puff", "Delay": 0.2, "Repeat": 5,
//                   "Every": 0.1, "Scatter": 10, "Sound": true }, ... ] }
// Types: puff (ExplosionSmall 7FC7C844 / ExplosionSmallSound 7FC7C878), fireball (ExplosionEffect 7FC7C718), cluster
// (ExplosionCluster 7FC7C910: a random number of fireballs scattered round the spot), spark (HitEffect 7FC85500, the
// laser hit spark burst), blast (ExplosionSpawn 7FC794C4: the torpedo / bomb impact explosion), sound (ExplosionSound
// 7FD50CF8); E2a, drawn by us: sprite (a soft ball / dot / solid square), ring (sprites on a circle that grows or
// shrinks), streaks (lines rushing into the spot), flash (a light, lighting.cpp: custom levels with lighting on); E2b: warp (the picture bends round the spot,
// gfx/warp.h: "lens" pulls it in, "shock" a travelling ring). Weapons name them ("Effect", the imploder's HoldEffect / ExplodeEffect / PullEffect / EndEffect, LaserEnd),
// Lua plays them with fx.effect. Default files are written when missing (never over an edited one).
// Game thread; effects run in game time (they wait while the game is paused).
#pragma once
#include "ctx.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace rt::effects {
// Plays effect file `name` at pos: scale grows sizes and distances, time stretches delays (2 = twice as slow), dir the
// way a spark sprays back from (null: from above). False when there is no such file (or it has no layers).
// tint: 0xRRGGBB for the layers whose Colour / EndColour is "bolt" (bolt_end.cpp: the bolt's own colour; -1 none)
// ride: a game handle: the drawn layers move and turn with that object (pos is still a world spot; -1 none)
// onHull: first moved to the nearest point of the ridden object's hull as it is drawn (its collision shape is coarser)
bool play(const std::string& name, const double pos[3], double scale = 1.0, double time = 1.0, const double* dir = nullptr,
          int tint = -1, u32 ride = 0xFFFFFFFFu, bool onHull = false);
bool exists(const std::string& name);
// A glow now at pos (sonic_mine.cpp: Rebel Strike's FXPARAM_GLOW): a camera-facing quad (the atlas' glow cell, added
// on top), half-width size -> endSize over life s (game time), colour rgb, alpha 255 -> endAlpha
void glow(const double pos[3], double size, double endSize, double life, const u8 rgb[3], double endAlpha = 255);
// The effect files in use (objects.cpp, every time the object files are read): name -> the file's JSON text
void setFiles(const std::map<std::string, std::string>& files);
// The effects' own pictures (objects.cpp, with setFiles): name -> its .png, a sprite layer's "Texture": "<name>"
void setTextures(const std::map<std::string, std::filesystem::path>& files);
// Writes the default effect files into dir that are not there yet (objects.cpp, the session's first seed)
void seed(const std::filesystem::path& dir);
// Once a frame (lua_update.cpp): the layers that are due; the drawn particles age, the flashes become lights
// (seconds: the game's frame time, slowed by game.set_speed, a paused world...)
void frame(Ctx& c, double seconds);
// E2a, once per world pass (hle_game.cpp hle_SprayParticlesDraw, after the weather): the drawn layers (sprite, ring,
// streaks) as camera-facing quads through the bridge's particle batch
void draw();
void clear();  // (pending layers and drawn particles; the game emitters below are not touched)

// The game's own emitters (fire decode 2026-12-09, API/research/fire/GAME-FIRE.md): an effect file's "fire" and
// "smoke_plume" layers started as the game's PARTICLEemitters, which burn until stopped. attach: a game handle to ride
// (0xFFFFFFFF: stand at pos), node: one of its model nodes (-1: the whole object, offset in its own axes; a node sits on
// the node itself, offset ignored), life: seconds until it goes out (-1: until stopped), fade: seconds it dies down.
// They start in frame() (the next one while the game runs); one goes when its object does.
struct EmitterSpec {
    double pos[3] = {0, 0, 0};
    u32 attach = 0xFFFFFFFFu;
    int node = -1;
    double offset[3] = {0, 0, 0};
    double scale = 1, life = -1, fade = 1;
};
struct EmitterInfo {
    int id = 0;
    std::string name;
    bool started = false;
    int burning = 0;  // game emitters alive
    u32 attach = 0xFFFFFFFFu;
    int node = -1;
};
int emitterStart(const std::string& name, const EmitterSpec& spec, std::string& why);  // its id, 0 (why) when not
bool emitterStop(int id, double fade = 1.0);  // false: no such emitter (gone already)
void emitterStopAll(double fade = 0.0);
std::vector<EmitterInfo> emitterList();

// Placed emitters (the level editor's EMITTERS, 2026-12-09): invisible spots keeping an effect file's fire /
// smoke_plume layers burning (started again whenever they go out), saved with a custom level as "emitters" in
// level.json: [ { "id", "effect", "pos": [x, y, z], "parent" (none), "scale" (1), "on" (true) }, ... ]. 32 at most.
// parent: a placed object's id (worldspawn::placedId) it rides; pos is then the offset in that object's own axes.
struct PlacedEmitter {
    int id = 0;  // (placedAdd: 0 = the next free one)
    std::string effect;
    double pos[3] = {0, 0, 0};
    double scale = 1;
    bool on = true;
    u32 parent = 0;
};
struct PlacedInfo {
    PlacedEmitter p;
    double world[3] = {0, 0, 0};  // where it is now
    bool parentHere = true;       // false: its parent object is not in the level now (it waits)
    int burning = 0;              // game emitters alive for it
};
// worldPos: p.pos is a world spot (with a parent: turned into the offset from the parent as it stands now)
int placedAdd(const PlacedEmitter& p, std::string& why, bool worldPos = true);  // its id, 0 (why) when not
std::string placedSet(const PlacedEmitter& p, bool worldPos = true);           // p.id's new settings; "" done, else why not
bool placedRemove(int id);
void placedClear();
std::vector<PlacedInfo> placedList();
nlohmann::json placedJson();
int placedLoad(const nlohmann::json& a, std::string& why);  // replaces them all; how many were placed (why: the last skipped)
// Shown (dots a tool draws and picks: placed_models / effects stores below), the selected one (0 none; picks counts clicks that picked one)
void placedShow(bool on);
bool placedShown();
int placedSelected(int* picks = nullptr);
void placedSelect(int id);
std::vector<std::string> emitterEffects();                  // the effect files with a fire / smoke_plume layer

// ---- the store (effects.cpp): the placed emitters, for tools that draw and move them (under s_pmu) ------------------
namespace detail {
struct Placed {
    PlacedEmitter p;
    int live = 0;            // its emitter (s_emitters), 0 none yet
    u32 liveHandle = 0;      // the parent handle it was started on
    double retryAt = 0;      // (s_now: the game made none, try again then)
    bool dirty = false;      // moved / changed: started again (once no drag holds it)
    bool parentOk = false;   // the parent is in the level now (rows / ppos its pose)
    double rows[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}, ppos[3] = {0, 0, 0};
    double world[3] = {0, 0, 0};  // where it is now (world)
};
// (under s_pmu)
extern std::mutex s_pmu;
extern std::map<int, Placed> s_placed;
extern int s_nextPlaced;
extern int s_selPlaced;  // the editor's selected one (0 none)
extern int s_placedPicks;  // clicks that picked one (Lua: the panel opens on a pick)
extern bool s_placedShow;  // drawn and clickable (the level editor in level edit)
extern bool s_placedHold;  // a drag / G holds one: not started again until it ends
void toLocal(const double rows[3][3], const double ppos[3], const double w[3], double out[3]);  // a world spot in the parent's axes
}  // namespace detail

// Other pictures for the game's explosion fireballs (fx.explosion_looks): each fireball picks one of `textures`
// (objects\textures\<name>.png, `frames` in a grid `columns` across, fire on black: added onto the picture) at random and
// plays it over its life in place of the game's 39; `original`: the share that keeps the game's own. No textures: all do.
struct ExplosionLooks {
    std::vector<std::string> textures;
    int frames = 36, columns = 6;
    double original = 0.3;
};
std::string setExplosionLooks(const ExplosionLooks& looks);  // "" done, else why not
bool explosionIsOurs(u32 sprite);                            // this fireball is drawn by drawExplosions (hle ExplosionSpriteDraw)
void drawExplosions();                                       // right after the game drew its fireballs (hle ExplosionSpritesDraw)

// The game's small effects now, at pos (bolt_end.cpp's built-in LaserEnd puff / spark): puff = ExplosionSmall (with
// sound: ExplosionSmallSound); spark = HitEffect, sprayed back along dir; false when the game's particles are off.
void puffNow(Ctx& c, const double pos[3], double size, bool sound, int kind = 0);
bool sparkNow(Ctx& c, const double pos[3], const double dir[3], double scale);
}  // namespace rt::effects
