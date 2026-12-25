// Crash and collision events (API 2.5 hook audit, 2026-12-12; the chosen option 9).
//
// How the game does it:
//   - Your craft: its flight update (around 7FC3D3B0) sweeps ahead (craft vt +0x29C) and on a hit calls vt +0x28C,
//     PLAYERcraft::Collide? 7FC3C35C (craft r3, collision record r4 = CollisionSweep's 0x60-byte record, hard r5),
//     shared by all 16 player craft vtables. It asks vt +0x27C for the damage (a fixed amount when r5 is set), sends
//     an object it hit a type 6 hit (ObjectSendHitByHandle? 7FC6D6B0, amount from vt +0x280), then hits your craft
//     through HitObject? 7FC6D64C: type 5 for ground / water, 6 for an object. The record: +0x00 point, +0x24
//     normal, +0x4C surface (0 object, 3 terrain, 4 water; others: other world shapes), +0x58 the object's handle.
//   - AI crafts: AiMoveCollide? 7FCE3E0C (object r3), after each AI move order (and per flight group member), sweeps
//     ahead by its speed; on a ground / object hit it sends itself a type 0 hit with no attacker (amount 2 for team 1,
//     40 otherwise) through HitObject? -> its own Damage (a TIE breaks apart).
//
// Both are wrapped (hle_PlayerCraftCollide / hle_AiMoveCollide in hle_game.cpp): the game's body runs as before, and
// what changed (your health; the AI object's health / whether it is gone) becomes "player_collide" / "object_crash".
// Nothing is queued unless a mod listens.
#include "collide_events.h"

#include "object_track.h"
#include "game_funcs.h"
#include "game_addrs.h"
#include "runtime.h"

#include <algorithm>
#include <cmath>

namespace rt::lua::collide {
namespace {

constexpr u32 kCraftHealth = 0x6F4;  // f32
constexpr u32 kObjHealth = 0xE4;     // s32 (AI objects)

bool s_wantPlayer = false, s_wantObjects = false;
std::vector<PlayerHit> s_player;
std::vector<ObjectCrash> s_objects;

float fin(float v) { return std::isfinite(v) ? v : 0.f; }

}  // namespace

void reset() {
    s_wantPlayer = s_wantObjects = false;
    s_player.clear(), s_objects.clear();
}

void want(bool player, bool objects) {
    s_wantPlayer = s_wantPlayer || player;
    s_wantObjects = s_wantObjects || objects;
}

void playerCollide(Ctx& c) {
    const u32 craft = c.r[3], rec = c.r[4];
    const bool hard = (c.r[5] & 0xFF) != 0;
    if (!s_wantPlayer || !guestPtr(craft) || !guestPtr(rec)) {
        gfn::PlayerCraftCollide_orig(c);
        return;
    }
    PlayerHit h{};
    h.surface = s32(pk32(rec + 0x4C));
    const u32 handle = pk32(rec + 0x58);
    h.handle = h.surface == 0 && handle != 0 && handle != 0xFFFFFFFFu ? handle : 0xFFFFFFFFu;
    for (int i = 0; i < 3; i++) h.point[i] = fin(pkf(rec + 4 * i)), h.normal[i] = fin(pkf(rec + 0x24 + 4 * i));
    h.hard = hard;
    const float before = fin(pkf(craft + kCraftHealth));
    gfn::PlayerCraftCollide_orig(c);
    h.damage = std::max(0.0, double(before) - double(fin(pkf(craft + kCraftHealth))));
    if (s_player.size() < 64) s_player.push_back(h);
}

void aiMoveCollide(Ctx& c) {
    const u32 obj = c.r[3];
    // an AI object with a NaN / infinite place or speed: its terrain sweep hits nothing (model_collision.cpp
    // HeightTerrainRayWalk); named once each, the first few (BUGS-AND-FIXES 4.j3)
    if (guestPtr(obj) && !std::isfinite(pkf(obj + 0xA8) + pkf(obj + 0xAC) + pkf(obj + 0xB0) + pkf(obj + 0xC0))) {
        static std::vector<u32> s_told;
        const u32 h = pk32(obj + 0x14);
        if (s_told.size() < 16 && std::find(s_told.begin(), s_told.end(), h) == s_told.end()) {
            s_told.push_back(h);
            logf("collide", "AI object %08X (handle %08X, class 0x%02X, vt %08X) has a NaN / infinite place or speed: (%g, %g, %g) speed %g",
                 obj, h, ::rt::track::objectClass(obj), pk32(obj + 0x80), pkf(obj + 0xA8), pkf(obj + 0xAC), pkf(obj + 0xB0),
                 pkf(obj + 0xC0));
        }
    }
    if (!s_wantObjects || !guestPtr(obj)) {
        gfn::AiMoveCollide_orig(c);
        return;
    }
    const u32 handle = pk32(obj + 0x14), vt = pk32(obj + 0x80);
    const s32 before = s32(pk32(obj + kObjHealth));
    const u32 cls = ::rt::track::objectClass(obj);
    float pos[3];
    for (int i = 0; i < 3; i++) pos[i] = fin(pkf(obj + 0xA8 + 4 * i));
    gfn::AiMoveCollide_orig(c);
    const bool gone = pk32(obj + 0x80) != vt || pk32(obj + 0x14) != handle;  // (freed / made again)
    const s32 after = gone ? 0 : s32(pk32(obj + kObjHealth));
    if (!gone && after >= before) return;  // no crash hit this frame
    ObjectCrash e{};
    e.handle = handle;
    e.cls = cls;
    for (int i = 0; i < 3; i++) e.pos[i] = gone ? pos[i] : fin(pkf(obj + 0xA8 + 4 * i));
    e.damage = double(before - std::max(after, s32(0)));
    e.destroyed = gone || after <= 0;
    if (s_objects.size() < 256) s_objects.push_back(e);
}

std::vector<PlayerHit> takePlayerHits() {
    std::vector<PlayerHit> v;
    v.swap(s_player);
    return v;
}
std::vector<ObjectCrash> takeObjectCrashes() {
    std::vector<ObjectCrash> v;
    v.swap(s_objects);
    return v;
}

}  // namespace rt::lua::collide
