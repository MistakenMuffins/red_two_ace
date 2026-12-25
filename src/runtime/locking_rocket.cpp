// Rebel Strike's hold-to-lock missiles (RS WPNplayerLockingRocket): see locking_rocket.h and RS-WEAPONS.md 2d.
#include "locking_rocket.h"
#include "bomb_bay.h"
#include "camera_api.h"
#include "custom_sound.h"
#include "game_addrs.h"
#include "hardpoints.h"
#include "hud_panels.h"
#include "objects.h"
#include "runtime.h"
#include "target_comp.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <vector>

namespace rt::lockrocket {
namespace {
constexpr u16 kButtonA = 0x0100;  // PAD_BUTTON_A: the primary trigger
constexpr u16 kButtonB = 0x0200;  // PAD_BUTTON_B: the secondary trigger
constexpr size_t kQueueMax = 8;   // WPNplayerLockingRocket's release queue
constexpr double kHoldLock = 0.1, kTapMax = 0.15, kVolleyStep = 0.1, kTapRise = 2.0, kTapWait = 0.5;


std::atomic<u16> s_pad{0};
std::atomic<u16> s_eat{0};  // (eaten)
u32 s_owned = 0;  // the craft whose secondary is ours now (owns)

// WPNplayerLockingRocket's state (RS offsets in RS-WEAPONS.md 2d)
struct State {
    u32 craft = 0, handle = 0;
    bool held = false;
    bool down = false;         // the trigger down last frame (a press: down now, not then)
    bool armed = false;        // B seen up since the reset (a B still down from a menu or the swap window is no press)
    double holdT = 0;          // how long B has been held
    bool lockMode = false;     // TargetComp_SetLockMode
    std::vector<u32> queue;    // released locks still to fire
    double queueT = 0;         // until the next one
    int tap = 0;               // the tap shot: 0 idle, 1 rising, 2 falling
    double tapV = 0, tapWait = 0;  // +0xCC, and the wait after it
    double regenT = 0;         // the ammo's regain timer
    bool primary = false;      // a LockOn primary (objects::OwnWeapons): A, our own ammo count
    s32 ammo = -1, ammoMax = 0;  // (the primary's: -1 unlimited)
    bool ownInit = false;      // own weapons' ammo filled for this craft
    s32 ownAmmo = -1;          // the secondary of ours (objects::OwnWeapons secondary): its count, -1 unlimited
    double ownCool = 0;        // until it can fire again
    double ownRegenT = 0;      // its AmmoRegen timer
};
State s;

void reset() {
    s = State{};
    targetcomp::clear();
}

// one missile at `target` (-1: none); false: none made. The count goes down by one. weapon 0: the LockOn primary's
bool fireOne(Ctx& c, u32 craft, u32 weapon, u32 target, const objects::Weave& w, const objects::LockOn& l, const objects::OwnWeapons& own) {
    const s32 ammo = weapon ? s32(rd32(weapon)) : s.ammo;
    if (ammo == 0) return false;
    const u32 made = weapon ? hardpoints::fireLocked(c, craft, weapon, target, w)
                            : hardpoints::fireLockedAs(c, craft, target, s32(std::lround(own.primaryDamage)), own.primarySpeed, 0,
                                                       own.primary, w, false);
    if (!made) return false;
    if (!weapon) bombbay::exitView(c, craft);  // (a primary shot leaves the bomb view, as the Y-wing's lasers do)
    if (ammo > 0) {  // (-1: unlimited)
        if (weapon) wr32(weapon, u32(ammo - 1));
        else s.ammo = ammo - 1;
    }
    const std::string& snd = cam::cockpitView() ? l.launchSoundCockpit : l.launchSound;
    if (!snd.empty()) csound::play(snd);
    return true;
}
// A secondary of ours (objects::OwnWeapons, 2026-12-15 the TIE bomber's bombs): on a craft the game gave no secondary
// (objects.cpp kSecondaryBase ""; the TIE fighter still has an empty weapon object, so its weapon is no test),
// B held launches the file's bomb / torpedo / cluster missile from the craft (hardpoints::launchFrom) every Cooldown s,
// from its Ammo (filled for each new craft: a respawn, a swap; -1 unlimited), one back every AmmoRegen s.
void ownSecondary(Ctx& c, u32 craft, const objects::OwnWeapons& own, double dt) {
    // (none, or the game's bomb weapon: bomb_bay.cpp; objects.cpp sets it only on a craft the game gave no secondary)
    if (own.secondary == objects::Fires::Laser || bombbay::wanted(craft)) {
        s.ownInit = false;
        return;
    }
    if (!s.ownInit) s.ownInit = true, s.ownAmmo = own.secondaryAmmo, s.ownCool = 0, s.ownRegenT = 0;
    if (rd32(gaddr::kGameState) != 0) return;
    if (own.secondaryRegen > 0 && s.ownAmmo >= 0 && s.ownAmmo < own.secondaryAmmo) {
        if ((s.ownRegenT += dt) >= own.secondaryRegen) s.ownRegenT -= own.secondaryRegen, s.ownAmmo++;
    } else {
        s.ownRegenT = 0;
    }
    if (s.ownCool > 0) s.ownCool -= dt;
    const bool b = (s_pad.load() & kButtonB) && hudui::shown();
    if (!b || s.ownCool > 0 || s.ownAmmo == 0) return;
    // (no LaunchSound in the file: the game's own, as hardpoints gunLaunch: the X-wing's torpedo, a TIE's missile)
    const u32 sound = !own.secondarySound.empty() ? 0xFFFFFFFFu : own.secondary == objects::Fires::Proton ? 0x5u : own.secondary == objects::Fires::Cluster ? 0xEAu : 0xFFFFFFFFu;
    if (!hardpoints::launchFrom(c, own.secondary, craft, s32(std::lround(own.secondaryDamage)), own.secondary == objects::Fires::Bomb ? 0.0 : 3.0, sound))
        return;
    if (s.ownAmmo > 0) s.ownAmmo--;
    s.ownCool = own.secondaryCooldown;
    if (const std::string& snd = cam::cockpitView() ? own.secondarySoundCockpit : own.secondarySound; !snd.empty()) csound::play(snd);
}
}  // namespace

void notePad(u16 buttons) { s_pad = buttons; }
u16 eaten() { return hudui::shown() ? s_eat.load() : u16(0); }

void ownAmmo(int& primary, int& secondary) {
    const u32 craft = rd32(gaddr::kPlayer);
    primary = secondary = -2;
    if (!guestPtr(craft) || craft != s.craft) return;
    if (s.primary) primary = s.ammo;
    if (s.ownInit) secondary = s.ownAmmo;
    else if (const u32 block = bombbay::blockOf(craft)) secondary = s32(rd32(block));
}

bool owns(u32 craft) { return craft && craft == s_owned; }

void refund(u32 craft) {
    const u32 weapon = playerSecondaryWeapon(craft);
    if (!guestPtr(weapon)) return;
    const s32 ammo = s32(rd32(weapon));
    const u32 max = rd32(weapon + 4);
    if (ammo >= 0 && u32(ammo) < max) wr32(weapon, u32(ammo + 1));
}

void frame(Ctx& c) {
    bombbay::frame(c);
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const double dt = std::clamp(std::chrono::duration<double>(now - last).count(), 0.0, 0.1);
    last = now;
    const u32 craft = rd32(gaddr::kPlayer);
    if (!guestPtr(craft)) {
        if (s.craft) reset();
        s_owned = 0;
        s_eat = 0;
        return;
    }
    // a new mission, a respawn's new craft, a craft swap (which may reuse the address: the handle tells)
    if (const u32 handle = rd32(craft + 0x14); craft != s.craft || handle != s.handle) reset(), s.craft = craft, s.handle = handle;
    const objects::OwnWeapons own = objects::ownWeapons(craft);
    ownSecondary(c, craft, own, dt);
    s_eat = u16((own.primary.lockOn.on ? kButtonA : 0) | (s.ownInit ? kButtonB : 0));
    // which trigger locks: a LockOn primary (A, its own count), else a LockOn secondary (B, the game's weapon count)
    const objects::SecondaryExtras ex = objects::secondaryExtras(craft);
    const bool primary = own.primary.lockOn.on;
    const objects::LockOn& l = primary ? own.primary.lockOn : ex.lockOn;
    const u32 weapon = primary ? 0 : l.on ? playerSecondaryWeapon(craft) : 0;
    if (primary != s.primary) {  // (a craft variant put on or off: the other weapon now)
        const s32 ownAmmo = s.ownAmmo;
        const bool ownInit = s.ownInit;
        reset(), s.craft = craft, s.handle = rd32(craft + 0x14), s.primary = primary;
        s.ownAmmo = ownAmmo, s.ownInit = ownInit;
    }
    if (primary && s.ammoMax == 0) s.ammo = own.primaryAmmo, s.ammoMax = own.primaryAmmo < 0 ? 1 : own.primaryAmmo;
    if (!weapon && !primary) {
        if (s_owned) reset(), s.craft = craft, s.handle = rd32(craft + 0x14);
        s_owned = 0;
        return;
    }
    s_owned = primary ? 0 : craft;
    if (rd32(gaddr::kGameState) != 0) return;  // (paused, a cutscene: everything waits)
    const u32 max = weapon ? rd32(weapon + 4) : u32(s.ammoMax);
    s32 ammo = weapon ? s32(rd32(weapon)) : s.ammo;
    // WPNplayerLockingRocket::ResetRegen / Update: one back every AmmoRegen s while below the maximum
    if (l.regen > 0 && ammo >= 0 && u32(ammo) < max) {
        s.regenT += dt;
        if (s.regenT >= l.regen) {
            s.regenT -= l.regen;
            ++ammo;
            if (weapon) wr32(weapon, u32(ammo));
            else s.ammo = ammo;
        }
    } else {
        s.regenT = 0;
    }
    // the trigger (the pad the game gets; only while the HUD shows: not in a mod window or a dying craft)
    const bool b = (s_pad.load() & (primary ? kButtonA : kButtonB)) && hudui::shown();
    const bool released = s.held && !b && s.armed;
    // a press of the primary's trigger leaves the bomb view, as a Y-wing's laser shot does (the game never sees it here)
    if (primary && b && !s.down) bombbay::exitView(c, craft);
    s.down = b;
    s.held = b && s.armed;
    if (!b) s.armed = true;
    const int have = ammo < 0 ? l.maxLocks : std::min(l.maxLocks, ammo);
    const int room = std::max(0, have - int(s.queue.size()));
    if (s.held) {
        s.holdT += dt;
        if (s.holdT >= kHoldLock) s.lockMode = true;
    } else if (released) {
        if (s.lockMode && targetcomp::count() > 0) {
            for (u32 h : targetcomp::takeLocks())
                if (s.queue.size() < kQueueMax) s.queue.push_back(h);
            s.queueT = 0;  // (the first leaves this frame)
        } else if (s.holdT < kTapMax && s.tap == 0 && s.tapWait <= 0 && room > 0 && targetcomp::count() == 0) {
            s.tap = 1, s.tapV = 0;
        }
        s.lockMode = false, s.holdT = 0;
    }
    // TargetComp: picks and locks while held (WPNplayerLockingRocket damage = TargetComp_SetDamagePerLock)
    targetcomp::Params p;
    p.lockMode = s.lockMode;
    p.room = room;
    p.range = l.range;
    p.lockSound = l.lockSound;
    p.allTargets = l.allTargets;
    if (primary) p.damagePerLock = own.primaryDamage;
    else if (const u32 cfg = rd32(craft + 0x37C), slot = rd32(weapon + 0x520); guestPtr(cfg) && slot < 4) p.damagePerLock = double(s32(rd32(cfg + 0x160 + 4 * slot)));
    targetcomp::update(c, dt, p);
    // the volley: one every 0.1 s, each homing on its own lock
    if (!s.queue.empty()) {
        s.queueT -= dt;
        objects::Weave w = primary ? own.primary.weave : ex.weave;  // (its TrailEffect)
        w.mode = l.volleyMode;
        if (l.volleyRs) w.size = l.volleySize, w.speed = l.volleySpeed, w.fadeIn = l.volleyFadeIn, w.fadeOut = l.volleyFadeOut;
        while (s.queueT <= 0 && !s.queue.empty()) {
            const u32 target = s.queue.front();
            s.queue.erase(s.queue.begin());
            if (!fireOne(c, craft, weapon, target, w, l, own)) {
                s.queue.clear();  // (no ammo left)
                break;
            }
            s.queueT += kVolleyStep;
        }
        if (s.queue.empty()) s.queueT = 0;
    }
    // the tap shot: +0xCC up at 2 / s, the missile at 1 (the file's Pattern: RS 4, jinks), down again, then a wait
    if (s.tap == 1) {
        s.tapV += kTapRise * dt;
        if (s.tapV >= 1) {
            s.tapV = 1, s.tap = 2;
            fireOne(c, craft, weapon, 0xFFFFFFFFu, primary ? own.primary.weave : ex.weave, l, own);
        }
    } else if (s.tap == 2) {
        s.tapV -= kTapRise * dt;
        if (s.tapV <= 0) s.tapV = 0, s.tap = 0, s.tapWait = kTapWait;
    } else if (s.tapWait > 0) {
        s.tapWait -= dt;
    }
}
}  // namespace rt::lockrocket
