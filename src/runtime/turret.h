// Turrets under Lua control (turret.cpp; thread "Control gun turrets from Lua", 2026-12-02).
//
// Every gun turret runs one shared update, TurretUpdate 7FCF87B8 (OBJturret+::Update): the Hoth turret and cannon,
// both tripods, the Yavin turret, the turbolaser and the Death Star turrets call it first in their own Update. It
// turns the gun towards the object whose handle is at +0x18C (turn +0x244 at +0x24C rad/s, tilt +0x248 at 90 deg/s,
// limits +0x250/+0x254 and +0x258/+0x25C; both 0 = free turn, tilt 0..90 deg), then sets the model's turn / tilt
// animation (anim +0x238, nodes +0x280 / +0x284, time = angle x +0x264 / +0x260) only when an angle moved more than
// half a degree from the last one it applied (+0x2D4 / +0x2D8), then runs the guns (WeaponsUpdate 7FCDCAA0). With no
// target the angles stay, and a turret that never aimed shows its model's rest pose (most point down).
//
// A held turret (world.spawn without act, world_spawn.h) is under a control of its own until Lua takes it: level
// (turn 0, tilt 0), no target, guns silent. world.turret(t, false) lets it go (the game aims it again).
//
// hle TurretUpdate: a turret under control has no target and our angles for the game's update (so the game turns
// its model and its guns fire along the barrel we chose), its target given back after; its guns hold fire unless
// auto_fire; weapon.fire shots go after its update. Turrets are remembered as their update runs, so
// world.turrets lists the level's own ones too. Not covered: the Hoth ion cannon, the Maw gun sphere / tower (their
// own updates). Lua: world.turret / turrets / turret_fire (LUA-API.md "Turrets").
//
// Threads: everything on the game's thread.
#pragma once
#include "ctx.h"
#include "lua_core.h"

namespace rt::turret {
// An object TurretUpdate ran for in the last second.
bool isTurret(u32 obj);
// Its AI guns hold fire (hle AiGunFire, world_spawn.cpp): under Lua control without auto_fire.
bool holdsFire(u32 obj);
// Its guns fire at what they see although it is held / pinned (world_spawn.cpp): under Lua control with auto_fire.
bool firesAtWill(u32 obj);
// A scaled turret (the level editor's S, world.scale: its matrix rows +0x84 / +0x90 / +0x9C longer than 1) has unit
// rows while its update runs (the game's aim needs them: scaled, its tilt stayed 0 and its turn jumped 3 deg every
// frame, BUGS-AND-FIXES 2.138). Row r's real length while that runs, else 1 (a skin's frame, weapon_models.cpp).
float rowScale(u32 obj, int r);
}  // namespace rt::turret

namespace rt::lua::turret {
// world.turret / turrets / turret_fire (lua_core.cpp start, after worldspawn::bind made the world table)
void bind(sol::state& lua);
// Lua reload: every turret goes back to the game
void reset();
// weapon.fire(h, n) on a turret (a world.turrets id or a world.spawn handle of one): every AI gun of it fires n times
// (at most 8 waiting) at its next update. false: not a turret; true with `why` empty = queued, else why not.
bool fireTurret(double id, int n, std::string& why);
}  // namespace rt::lua::turret
