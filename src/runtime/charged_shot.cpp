// The hold-B charged shot for every player craft: see charged_shot.h.
#include "charged_shot.h"

#include "control.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "objects.h"
#include "runtime.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace rt {
void hle_AiIonBoltFire(Ctx& c);  // (bolt_pool.cpp: IonGlow / IonColour, weapon_fire "ion", bolt banks)
}

namespace rt::charged {
namespace {
using objects::ChargedShot;

// The weapon block (secondary; craft +0xA14 Y-wing, +0xA20 B-wing, ...): +0x0C weapons off, +0x0D B held last frame,
// +0x0E charging, +0x10 hold seconds, +0x518 charge seconds (hold - start), +0x51C can charge
constexpr u32 kOff = 0x0C, kWasHeld = 0x0D, kCharging = 0x0E, kHold = 0x10, kChargeT = 0x518, kCanCharge = 0x51C;

int s_override = -1;  // player.set_charged_shot (-1: the file's)
bool s_hum = true;
std::vector<Event> s_events;
// our own hum (the crafts with no charge of their own): SfxPlay's voice, its craft, the frame it was last kept going
u32 s_loop = 0xFFFFFFFFu, s_loopCraft = 0;
int s_loopIdle = 0;

const char* nameOf(int mode) {
    switch (mode) {
    case objects::kChargeNative: return "native";
    case objects::kChargeIon: return "ion";
    case objects::kChargeLua: return "lua";
    default: return "none";
    }
}
int modeOf(const ChargedShot& s) {
    int m = s_override >= 0 ? s_override : s.mode;
    if (m == objects::kChargeNative && !s.native) m = objects::kChargeIon;  // (no ion cannon of its own)
    if (m == objects::kChargeIon && s.native) m = objects::kChargeNative;   // (its own is the ion shot)
    return m;
}
void queue(int kind, float charge, float time, bool full, bool fired, int mode) {
    if (s_events.size() >= 64) return;
    s_events.push_back({kind, charge, time, full, fired, nameOf(mode)});
}

// a call to a game function by its address (the craft's weapons interface slots)
u32 s_target = 0;
void callTarget(Ctx& c) { dispatch(c, s_target); }
// the craft's weapons interface (craft +0xE0; its vtable at +0xC0): +0x58 ChargeFraction, +0x70 ChargeStart, +0x74
// ChargeEnd(fired), +0x78 ChargeTick(charge seconds). The B-wing, Y-wing and T-16 have their own (hum loop, its pitch)
void ifaceCall(Ctx& c, u32 craft, u32 slot, u32 r4, double f1) {
    const u32 iface = craft + 0xE0, vt = pk32(iface + 0xC0);
    if (!guestPtr(vt)) return;
    const u32 fn = pk32(vt + slot);
    if (!fn) return;
    s_target = fn;
    ::rt::control::guestCall(c, callTarget, {iface, r4}, {f1});
}
void callSfxPitch(Ctx& c) { dispatch(c, GA(0x80011BF8u)); }  // SfxLoopSetPitch? (voice r3, 0x80 r4, pitch r5)

void humStop(Ctx& c) {
    if (s_loop == 0xFFFFFFFFu) return;
    ::rt::control::guestCall(c, gfn::SfxLoopStop, s_loop);
    s_loop = 0xFFFFFFFFu, s_loopCraft = 0;
}
// the hum: the native crafts' own (their interface), else ours (the Y-wing's sounds by default)
void cueStart(Ctx& c, u32 craft, const ChargedShot& s) {
    if (!s_hum) return;
    if (s.native) return ifaceCall(c, craft, 0x70, 0, 0.0);
    humStop(c);
    if (s.sound < 0) return;
    s_loop = ::rt::control::guestCall(c, gfn::SfxPlay, u32(s.sound), 0x40);
    s_loopCraft = craft, s_loopIdle = 0;
}
void cueTick(Ctx& c, u32 craft, const ChargedShot& s, double t) {
    if (!s_hum) return;
    if (s.native) return ifaceCall(c, craft, 0x78, 0, t);
    if (s_loop == 0xFFFFFFFFu) return;
    s_loopIdle = 0;
    const double f = std::clamp(t / s.time, 0.0, 1.0);
    ::rt::control::guestCall(c, callSfxPitch, s_loop, 0x80, u32(0x1000 + int(12287.0 * f)));  // (as the Y-wing's 7FC67FD4)
}
void cueEnd(Ctx& c, u32 craft, const ChargedShot& s, bool fired) {
    if (s.native) {
        if (s_hum) ifaceCall(c, craft, 0x74, fired ? 1u : 0u, 0.0);  // (stops its hum; fired: its fire sound)
        return;
    }
    humStop(c);
    if (fired && s.fireSound >= 0) ::rt::control::guestCall(c, gfn::SfxPlay, u32(s.fireSound), 0x40);
}

double lerp(double a, double b, double f) { return a + (b - a) * f; }

// The generic charged ion shot (a craft with no ion cannon of its own): its SecondaryHardpoints, else `bolts` side by
// side at its nose, each auto-aimed as the game's own (LaserAutoAim 7FC6D310: 2000 range, 3.6 deg cone, 1.5 deg turn)
// and fired through AiIonBoltFire as the player's ion shot (look 2, r7 1), numbers blended by the charge
void fireIon(Ctx& c, u32 craft, const ChargedShot& s, double f) {
    const double width = lerp(s.bMin, s.bMax, f), length = lerp(s.aMin, s.aMax, f), speed = lerp(s.speedMin, s.speedMax, f);
    const u32 damage = u32(std::max(0.0, std::round(lerp(s.damageMin, s.damageMax, f))));
    const u32 owner = pk32(craft + 0x14);
    const double craftSpeed = pkf(craft + 0xC0);
    std::vector<std::array<float, 3>> pts;
    objects::secondaryPoints(craft, pts);
    if (pts.empty()) {
        const double right[3] = {pkf(craft + 0x84), pkf(craft + 0x88), pkf(craft + 0x8C)};
        const double fwd[3] = {pkf(craft + 0x9C), pkf(craft + 0xA0), pkf(craft + 0xA4)};
        const double pos[3] = {pkf(craft + 0xA8), pkf(craft + 0xAC), pkf(craft + 0xB0)};
        for (int b = 0; b < s.bolts; b++) {
            const double side = (double(b) - double(s.bolts - 1) * 0.5) * s.spacing;
            std::array<float, 3> p;
            for (int k = 0; k < 3; k++) p[size_t(k)] = float(pos[k] + right[k] * side + fwd[k] * 2.0);
            pts.push_back(p);
        }
    }
    const u32 mtx = (c.r[1] - 0x180u) & ~0xFu;
    for (const std::array<float, 3>& p : pts) {
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2])) continue;
        for (u32 k = 0; k < 0x40; k += 4) wr32(mtx + k, pk32(craft + 0x84 + k));  // (rows, position +0x24)
        for (u32 k = 0; k < 3; k++) wrf(mtx + 0x24 + 4 * k, p[k]);
        ::rt::control::guestCall(c, gfn::LaserAutoAim, {mtx, craft + 0x84, 0x29}, {2000.0, 0.998, 0.02617994}, mtx);
        ::rt::control::guestCall(c, hle_AiIonBoltFire, {mtx, 2, damage, owner, 1}, {width, length, speed, craftSpeed, 0.0}, mtx);
    }
}
}  // namespace

std::vector<Event> takeEvents() {
    std::vector<Event> out;
    out.swap(s_events);
    return out;
}

bool setMode(const std::string& mode, bool hum) {
    int m = -1;
    if (mode == "native") m = objects::kChargeNative;
    else if (mode == "ion") m = objects::kChargeIon;
    else if (mode == "none") m = objects::kChargeNone;
    else if (mode == "lua") m = objects::kChargeLua;
    else if (!mode.empty()) return false;
    s_override = m, s_hum = hum;
    return true;
}

std::string modeName(u32 craft) {
    ChargedShot s;
    return objects::chargedShot(craft, s) ? nameOf(modeOf(s)) : "";
}
double chargeTime(u32 craft) {
    ChargedShot s;
    return objects::chargedShot(craft, s) ? s.time : 1.5;
}
double chargeStart(u32 craft) {
    ChargedShot s;
    return objects::chargedShot(craft, s) ? s.start : 0.3;
}

// diagnostics (lua log "charged:"): a line when what the hook sees changes (once per change, not every frame)
std::string s_lastNote;
void note(const std::string& n) {
    if (n == s_lastNote) return;
    s_lastNote = n;
    logf("charged", "%s", n.c_str());
}

void reset() {
    s_override = -1, s_hum = true;
    s_events.clear();
}

void frame(Ctx& c) {
    if (s_loop == 0xFFFFFFFFu) return;
    const u32 craft = pk32(gaddr::kPlayer);
    if (!guestPtr(craft) || craft != s_loopCraft || ++s_loopIdle > 2) humStop(c);
}
}  // namespace rt::charged

namespace rt {
namespace ch = charged;
// WeaponTrigger 7FC397D4 (hle; weapon block r3, pad r4 = craft +0x380) -> 0 nothing, 1 a tap (fire the secondary),
// 2 the craft's own charged shot (only the B-wing, Y-wing and T-16 act on it). The game's logic (CHARGED-SHOT.md
// section 3) with the craft file's ChargedShot / ChargeTime / ChargeStart / ChargeNeedsFull, the Lua events and the
// generic shot. A craft with "none" and no Lua mode runs the game's own code.
void hle_WeaponTrigger(Ctx& c) {
    using namespace ::rt::charged;
    const u32 b = c.r[3], pad = c.r[4];
    const u32 craft = pk32(gaddr::kPlayer);
    objects::ChargedShot s;
    if (!guestPtr(b) || !guestPtr(pad) || !guestPtr(craft) || !objects::chargedShot(craft, s)) {
        char n[160];
        std::snprintf(n, sizeof n, "game's own (block %08X pad %08X craft %08X type %u: no data)", b, pad, craft,
                      guestPtr(craft) ? pk32(craft + 0x368) : 0xFFFFFFFFu);
        ch::note(n);
        return ORIG(WeaponTrigger)(c);
    }
    const int mode = ch::modeOf(s);
    {
        char n[200];
        std::snprintf(n, sizeof n, "craft %08X type %u block %08X (pad %08X): mode %s (file %d, override %d), native %d, "
                      "start %.2f s, time %.2f s, held %d, charging %d, off %d", craft, pk32(craft + 0x368), b, pad,
                      ch::nameOf(mode), s.mode, ch::s_override, int(s.native), s.start, s.time,
                      int((pk32(pad + 4) & pk32(pad + 0xDC)) != 0), int(pk8(b + 0x0E)), int(pk8(b + 0x0C)));
        ch::note(n);
    }
    if (mode == objects::kChargeNone && !s.native) {
        wr8(b + kCanCharge, 0);
        return ORIG(WeaponTrigger)(c);
    }
    const bool canCharge = mode != objects::kChargeNone;
    if (!s.native) wr8(b + kCanCharge, canCharge ? 1 : 0);  // (player.get_ion_charge finds the block by it)
    auto ret = [&](u32 v) { c.r[3] = v; };

    wrf(b + kChargeT, 0.0);
    if (pk8(b + kOff) != 0) {
        const bool was = pk8(b + kCharging) != 0;
        wrf(b + kHold, 0.0), wr8(b + kCharging, 0);
        if (s.native) ch::ifaceCall(c, craft, 0x74, 0, 0.0);  // (as the game: its hum stops)
        else if (was) ch::humStop(c);
    }
    const bool held = (pk32(pad + 4) & pk32(pad + 0xDC)) != 0;
    if (held) {
        const double dt = pkf(GA(0x80095D78u));  // ([r13-0x5028]: the frame's seconds)
        const double hold = pkf(b + kHold) + (std::isfinite(dt) ? dt : 0.0);
        wrf(b + kHold, hold);
        if (pk8(b + kCharging) == 0) {
            if (canCharge && pk8(b + kOff) == 0 && hold >= s.start) {
                wr8(b + kCharging, 1);
                ch::cueStart(c, craft, s);
                ch::queue(ch::kStart, 0.f, 0.f, false, false, mode);
            }
        } else {
            const double t = hold - s.start;
            wrf(b + kChargeT, t);
            ch::cueTick(c, craft, s, t);
            const double f = std::clamp(t / s.time, 0.0, 1.0);
            ch::queue(ch::kTick, float(f), float(t), f >= 1.0, false, mode);
        }
        wr8(b + kWasHeld, 1);
        return ret(0);
    }
    if (pk8(b + kWasHeld) == 0) return ret(0);
    const double t = pkf(b + kHold) - s.start;
    wrf(b + kChargeT, t);
    wr8(b + kWasHeld, 0), wrf(b + kHold, 0.0);
    if (pk8(b + kCharging) == 0) return ret(pk8(b + kOff) != 0 ? 0 : 1);  // (a tap: the secondary)
    wr8(b + kCharging, 0);
    const double f = std::clamp(t / s.time, 0.0, 1.0);
    const bool full = f >= 1.0, shoots = full || (!s.needsFull && f > 0.0);
    const bool fires = shoots && mode != objects::kChargeLua;
    ch::cueEnd(c, craft, s, fires);
    ch::queue(ch::kRelease, float(f), float(std::max(t, 0.0)), full, fires, mode);
    if (!fires) return ret(0);
    if (mode == objects::kChargeNative) return ret(2);  // (the craft's own ion cannon, from block +0x518)
    ch::fireIon(c, craft, s, f);
    return ret(0);
}

// HomingWeaponUpdate 7FC39BF0 (hle; weapon block r3, craft r4) -> 0 / 1 a tap / 2 the charged shot. The lock-on
// secondaries (kinds 1 / 3) and the ion crafts' charged shot (B-wing 7FC4E974, Y-wing 7FC67F10, T-16 7FC5C624, and
// 7FC55D48 / 7FC66144) go through here, not WeaponTrigger (test 2026-12-20: hold B on the B-wing never reached
// it). The charge itself is MissileTryLock 7FC6A938's (seeker = block +0x18: +4 hold s, +0x19C charging; start after a
// fixed 0.3 s; charge seconds written to block +0x518 when +0x51C is set; at release 2 only when the interface's
// fraction is 1). Around the game's code: the Lua events, "lua" (the release fires nothing), "none" (no charging), and
// for a craft without its own cannon "ion" / "lua" charging with our hum and, for "ion", the generic shot.
void hle_HomingWeaponUpdate(Ctx& c) {
    using namespace ::rt::charged;
    const u32 b = c.r[3], craft = c.r[4];
    objects::ChargedShot s;
    if (!guestPtr(b) || !guestPtr(craft) || craft != pk32(gaddr::kPlayer) || !objects::chargedShot(craft, s))
        return ORIG(HomingWeaponUpdate)(c);
    const int mode = ch::modeOf(s);
    const u32 seeker = b + 0x18;
    const u8 canWas = pk8(b + kCanCharge);
    if (mode == objects::kChargeNone) wr8(b + kCanCharge, 0);
    else if (!s.native) wr8(b + kCanCharge, 1);
    const bool was = pk8(seeker + 0x19C) != 0;
    ORIG(HomingWeaponUpdate)(c);
    u32 ret = c.r[3];
    if (mode == objects::kChargeNone) {
        if (s.native) wr8(b + kCanCharge, canWas);  // (its own flag back for another mode later)
        return;
    }
    const bool now = pk8(seeker + 0x19C) != 0;
    const double t = std::max(0.0, double(pkf(b + 0x518)));
    const double f = std::clamp(t / s.time, 0.0, 1.0);
    {
        char n[200];
        std::snprintf(n, sizeof n, "homing: craft %08X type %u block %08X: mode %s (file %d, override %d), native %d, "
                      "charging %d -> %d, ret %u", craft, pk32(craft + 0x368), b, ch::nameOf(mode), s.mode,
                      ch::s_override, int(s.native), int(was), int(now), ret);
        ch::note(n);
    }
    if (!was && now) {
        if (!s.native) ch::cueStart(c, craft, s);
        ch::queue(ch::kStart, 0.f, 0.f, false, false, mode);
    }
    if (now) {
        if (!s.native) ch::cueTick(c, craft, s, t);
        ch::queue(ch::kTick, float(f), float(t), f >= 1.0, false, mode);
    }
    if (was && !now) {
        const bool full = f >= 1.0 || ret == 2;
        const bool shoots = s.native ? ret == 2 : (full || (!s.needsFull && f > 0.0));
        const bool fires = shoots && mode != objects::kChargeLua;
        if (!s.native) ch::cueEnd(c, craft, s, fires);
        ch::queue(ch::kRelease, float(full ? 1.0 : f), float(t), full, fires, mode);
        if (mode == objects::kChargeLua && ret == 2) ret = 0;  // (the craft's own cannon stays quiet: the mod's turn)
        if (!s.native && fires && mode == objects::kChargeIon) ch::fireIon(c, craft, s, full ? 1.0 : f);
    }
    c.r[3] = ret;
}
}  // namespace rt
