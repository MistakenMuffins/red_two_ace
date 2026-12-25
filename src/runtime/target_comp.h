// Rebel Strike's targeting computer locks (RS TargetComp_*, RS-WEAPONS.md 2d; names in debug\rebel-strike\functionNames.txt),
// ported 1:1 for the hold-to-lock missiles (locking_rocket.cpp). Nothing from the RS disc is shipped: the four red
// arrows are its hud_lckarw_t / _r / _b / _l made from the player's own disc (rs_import "png@<texture>"); without a
// disc they are drawn as plain arrowheads.
//
// TargetComp_PickAlongAim: the live enemy fighter in front of the camera within the range nearest the aim line (RS
// sorts by |d| (|d| - t), t = d along the aim; no cone). TargetComp_Update / TryLock / AddLock: a new pick locks after
// 0.01 s, each further lock on it every 0.1 s, only with a clear line (a world ray) and while (its locks) x (a missile's
// damage) is below its health; a full list drops its oldest lock; each lock plays LockSound. Locks on dead targets go.
// TargetComp_Draw: four arrows round each lock's target, their animation running 1 -> 0 at 4 / s: offset 20 + 20 anim
// HUD units, turned 45 anim degrees, alpha 0.55 (1 - anim) x the HUD's fade; red (FF5032) lerping to white as the
// targeting computer view fades in (3 / s). A second lock on a target is drawn only while it animates.
#pragma once
#include "ctx.h"

#include <string>
#include <vector>

struct ImDrawList;

namespace rt::targetcomp {
struct Params {
    bool lockMode = false;     // B held long enough (TargetComp_SetLockMode)
    int room = 0;              // locks allowed now: min(MaxLocks, ammo) - queued (TargetComp_SetMaxLocks)
    double damagePerLock = 0;  // a missile's damage (TargetComp_SetDamagePerLock)
    double range = 2000;
    std::string lockSound;     // a sound file name ("" none)
    bool allTargets = false;   // every live enemy (the weapon file's LockTargets "all"), not only fighters
};
// Game thread, every frame from locking_rocket.cpp: picks and locks while p.lockMode (else only drops dead locks)
void update(Ctx& c, double dt, const Params& p);
// Game thread: the locks' target handles, oldest first, and the list emptied (TargetComp_TakeLocks)
std::vector<u32> takeLocks();
size_t count();
// Game thread: all locks dropped, the pick forgotten (TargetComp_ClearLocks; a new craft, the weapon gone)
void clear();
// Render thread (gfx/menu.cpp, inside an ImGui frame): the lock arrows
void draw(ImDrawList* dl, float ui);
}  // namespace rt::targetcomp
