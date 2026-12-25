// Craft variants (2026-12-15): a craft the player flies that is one of the game's own player crafts (the "base": its
// cockpit, flight, weapons and sounds) drawn outside as another model (a player skin, weapon_models attachPlayer).
// Built in, on the snowspeeder: the V-wing (vwing.glb; twice its boost, lasers that overheat, homing cluster missiles).
// Built in, on the player TIE fighter (its cockpit kept): the TIE interceptor (the disc's AI model rl:tieinter, the
// A-wing's speeds, its guns from its Ship Editor nodes) and Rebel Strike's player TIE Bomber (OBJtieBomberPlayer,
// API\research\tie-bomber\TIE-BOMBER.md: RS's stats, no lasers, hold-to-lock homing missiles on A, bombs on B with the
// Y-wing's bomb view, RS's chase / cockpit cameras and sounds; the model rs:TieBomber_ply from a Rebel Strike disc, else
// the disc's AI bomber rl:tiebomber@full). Each variant has its own stats file (objects\playercraft_<id>.json, objects.h
// addCraftFile): while it is flown the base craft's values (speeds, health, weapon files, Hardpoints, cameras ...) come
// from that file, a field it leaves out being the base's; the built-ins' files are written once. Mods add more with
// crafts.add_variant. crafts.list() lists them; player.swap_craft, a custom level's player.craft and level.set_craft take
// their ids; player.craft() gives the id while one is flown.
// The model goes back on by itself after a respawn (a new craft object drops a skin).
#pragma once
#include "ctx.h"

#include <string>
#include <vector>

namespace rt::variants {

struct Variant {
    std::string id, name, model;  // "tie_bomber", "TIE BOMBER", "rs:TieBomber_ply" (any weapon model name)
    std::string fallback;         // a model to use when `model` can't be had ("" none: the base's own look)
    int base = -1;                // the craft flown (a craftswap index)
    std::string stats;            // its stats file (objects\\<stats>.json; default playercraft_<id>): the base's values while flown
    double scale = 1, rot[3] = {}, off[3] = {};
    bool builtin = false;
};

int find(const std::string& id);  // its number, -1 not a variant (case-insensitive)
const Variant* get(int v);
const std::vector<Variant>& all();  // (the first call registers the built-ins' stats files: before the first level load)
// a mod's own (crafts.add_variant): "" fine, else why. An id used before is replaced (not a built-in's, not a craft's)
std::string add(const Variant& v);
// Takes every added one out again (a custom level's own mods start or go, lua_core.cpp startMap: the mods that load
// next add theirs). Nothing is flown then.
void dropAdded();

// Game thread.
int active();              // the variant flown now, -1 none
int armed();               // the variant to put on once its base craft is flown (a swap or a level start), -1 none
void arm(int v);           // (-1 clears)
void select(int v);        // put on now (the base is flown), -1 takes it off
void frame();              // once a frame: the skin on (again), or off when another craft is flown
// A custom level's craft variant ("" none): levelStart (each start / Play of it) arms it, or takes a variant off
void setLevel(const std::string& id);
const std::string& level();  // (setLevel's id, "" none)
void levelStart();
// the id to report for a craft index: the active / armed variant's when it is that base, else the craft's own
std::string nameFor(int craftIndex, bool armedToo);

}  // namespace rt::variants
