// Rebel Strike's hold-to-lock missiles (RS WPNplayerLockingRocket::Update, RS-WEAPONS.md 2d), for a player craft whose
// WeaponSecondary file has "LockOn": true (objects.h LockOn; the A-wing's rs_missile.json). No new hook: B is read from
// the pad the game gets (input.cpp notePad), the game's own secondary launches are swallowed (hardpoints.cpp launch:
// owns / refund) and the missiles leave through hardpoints::fireLocked from our frame.
//
//   Hold B 0.1 s: lock mode (target_comp.cpp) with room for min(MaxLocks, ammo) - queued locks.
//   Let go with locks: they move to the queue (at most 8); the first missile leaves at once, then one every 0.1 s,
//   each homing on its own lock and flying VolleyPattern (RS: straight).
//   A tap (let go within 0.15 s, no locks, room): +0xCC rises at 2 / s; at 1 (0.5 s) one missile flies the file's
//   Pattern (RS pattern 4, jinks) with no set target (it seeks); +0xCC falls back over 0.5 s, then 0.5 s more wait.
//   Ammo: the game's own count (weapon +0), one back every AmmoRegen s (RS 12, +1 / 10 s).
// The player's own weapons (2026-12-15, the TIE bomber; objects::OwnWeapons): a WeaponPrimary file with "LockOn" does the
// same from A (the game no longer gets A), its missiles the A-wing RS missile's launch (hardpoints::fireLockedAs) from its own Ammo;
// a craft the game gave no secondary drops its WeaponSecondary file's bombs (or torpedoes / cluster missiles) from B.
#pragma once
#include "ctx.h"

namespace rt {
// hle_game.cpp: the player craft's secondary weapon (count +0, maximum +4, slot +0x520), 0 none
u32 playerSecondaryWeapon(u32 craft);
}  // namespace rt

namespace rt::lockrocket {
// input thread (input.cpp poll): port 1's buttons as the game gets them
void notePad(u16 buttons);
// game thread, every frame (hardpoints.cpp frame)
void frame(Ctx& c);
// input thread (input.cpp poll, after notePad): port 1's buttons the game must not get: A while the primary is our
// lock-on missiles, B while the secondary is ours (else A fires the lasers, B opens the wingman orders on a TIE)
u16 eaten();
// game thread (player.get_weapon_ammo): our own weapons' counts on your craft, -1 unlimited, -2 none of ours
void ownAmmo(int& primary, int& secondary);
// game thread (hardpoints.cpp launch): the craft's secondary is ours: the game's own launch makes nothing ...
bool owns(u32 craft);
// ... and gives back the one it took from the count
void refund(u32 craft);
}  // namespace rt::lockrocket
