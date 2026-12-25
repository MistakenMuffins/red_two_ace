// The flying parts of a custom ship (2026-12-22, API\research\custom-entity-models\PLAN.md build order 5): what the marker
// objects of a model worn by a game object (weapon_models.h skins, "Host": "ship" and the other fighter words) do while it
// flies. The player craft's model (weapon_models attachPlayer: craft variants) gets the same, but for "_secondary" (its
// points are the craft file's SecondaryHardpoints).
//
//  - "_contrail(s)" (a wingtip): a thin white trail while it moves, the game's own missile trail (FXTrailCreate 7FC7AD78,
//    FXTrailFeed 7FC7AE74 each frame, FXTrailRelease 7FC7AE18: it fades out in a second), API\research\contrails\CONTRAILS.md
//  - "_smoke" (a gun): a puff of an effect file (objects\effects\gun_smoke.json, or the Entity block's "FireSmoke", "none"
//    off) as the gun fires, and thinner ones for a second after its last shot. A "_smoke" goes with the "_muzzle" nearest
//    to it: it smokes for that one's shots only
//    (the player's craft: each shot too). Lasers that overheat (the weapon file's HeatTime, objects.h CraftExtras): no puff
//    a shot, every "_smoke" smokes as they get hot and thickly until they are cool (gunHeat)
//  - "_secondary" (a pod, a bomb bay): its missiles, torpedoes and bombs leave from there, in turn (SecondaryLaunch)
//  - "_glow" (an engine; a model of Type "ship", no beacon / strobe / blink word in the name) grows with its speed
//    (enginePower, model_damage.cpp draws it). The player's craft with a "BoostTrail" colour in its file (objects.h
//    CraftExtras) draws a see-through line of it behind each one while it boosts (craft +0x484 above 1)
//
// Game thread.
#pragma once
#include "ctx.h"

namespace rt::shipparts {
// Once a frame (lua_update.cpp, after world_spawn's): speeds, trails, the smoke still to come. dt 0: paused
void frame(Ctx& c, bool inMission, double dt);
// A laser or ion bolt of the object with this handle just left from mtx (lua_player.cpp noteFire): its smoke
void fired(u32 handle, u32 mtx);
// The player craft's lasers (objects.cpp laserHeatUpdate), every frame: how hot (0..1), and off until they are cool
void gunHeat(u32 handle, double heat, bool cooling);
// Its speed over its class's top speed: 0 standing, 1 flat out, 1.5 at most (boosting). 1: not known
float enginePower(u32 obj);

// Round one missile / torpedo / bomb launch of the object with this handle: the launch matrix's place (mtx +0x24) is its
// next "_secondary" for as long as this lives, then what it was (it may be the object's own matrix). Its way stays.
class SecondaryLaunch {
public:
    SecondaryLaunch(u32 handle, u32 mtx);
    ~SecondaryLaunch();
    SecondaryLaunch(const SecondaryLaunch&) = delete;
    SecondaryLaunch& operator=(const SecondaryLaunch&) = delete;

private:
    u32 at_ = 0;  // (0: nothing moved)
    u32 was_[3] = {};
};
}  // namespace rt::shipparts
