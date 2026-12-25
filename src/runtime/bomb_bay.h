// The Y-wing's bomb weapon on a player craft the game gives no secondary (2026-12-15, the TIE bomber; API\BUGS-AND-FIXES.md
// 2.94): a copy of the Y-wing's secondary weapon block (the Y-wing keeps its own at craft +0xA14, 0x530 bytes; the player
// TIE is only 0xDA0 bytes and has none), made with the game's allocator for the craft and run by the game's own bomb code:
// CraftFireSecondary? 7FC3A7A0 (first B press: the bomb camera and sight, then each press drops a bomb, BombDrop) and
// SecondaryFrameUpdate? 7FC39E0C, from the craft's fire entry (vt +0x370) as the Y-wing's PLAYERcraftYWing::FireLasers
// does. The block's launcher table is the Y-wing's (0x7FDC8858: +0x08 / +0x0C sight on / off, +0x10 draw, +0x14 drop
// point, +0x18 drop sound); its count, damage and blast radius come from the craft's WeaponSecondary file (written to the
// craft's config, slot 3) through WeaponInit. On top of the Y-wing's (Rebel Strike's WPNPlayerBomb): one bomb back every
// AmmoRegen s up to Ammo, the file's DropOffset for where they leave and its LaunchSound / LaunchSoundCockpit for the drop.
//
// Which crafts: a craft whose WeaponSecondary file has "Fires": "bomb" and the game gives no secondary
// (objects::OwnWeapons::secondary), of a class whose fire entry is hooked: the TIE fighter (craft 8) so far. Others keep
// AceLoader's own launcher (locking_rocket.cpp ownSecondary).
#pragma once
#include "ctx.h"

namespace rt::bombbay {
// game thread: the block of this player craft, 0 none (not made yet, or the craft takes none)
u32 blockOf(u32 craft);
// game thread: the craft's file asks for the game's bomb weapon and its class can take one
bool wanted(u32 craft);
// game thread (hle_TieFireLasers): the craft's block made (again)
void make(Ctx& c, u32 craft);
// game thread (hle_WeaponsIfaceReset): the craft's weapons were set up again
void noteReset(u32 craft);
// game thread: leave the bomb view (as a laser shot does on the Y-wing), when the craft fires its primary
void exitView(Ctx& c, u32 craft);
// The block's bomb sight switched on / off with the craft's weapons; its draw (the craft's draw pass, r4). Both only
// once the sight has its texture (the Y-wing's art in): a sight with none crashed the game (7FC69634, 2026-12-15)
void sightOn(Ctx& c, u32 craft, bool on);
void draw(Ctx& c, u32 craft, u32 r4);
// The Y-wing's art (its base pack: the HUD's bomb icon, the sight's texture) streamed in for the block: true once in
bool artReady(Ctx& c);
// Every frame (locking_rocket.cpp frame): the art freed once no craft with the block is flown (a swap, a variant change,
// the end)
void frame(Ctx& c);
// game thread (hle_TieFireLasers, dt = the frame's): AmmoRegen, one bomb back every that many s up to the block's maximum
void regen(u32 craft, double dt);
}  // namespace rt::bombbay
