// Laser bolt pool banks: see bolt_pool.h.
#include "bolt_pool.h"
#include "control.h"
#include "distant_fire.h"
#include "entity_skins.h"
#include "game_funcs.h"
#include "game_addrs.h"
#include "gfx_settings.h"
#include "hardpoints.h"
#include "lua_player.h"
#include "objects.h"
#include "runtime.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>

namespace rt::boltpool {
namespace {

constexpr int kMaxBanks = 8;
constexpr u32 kBlocks = 10, kBolts = 32, kRecord = 0x74;
constexpr u32 kBlockBytes = 0xF00;                           // a block's records (32 x 0x74, copied 120 B at a time)
constexpr u32 kArrayBytes = kBlocks * kBlockBytes;           // 38400: the records ([kArrayPtr])
constexpr u32 kListBytes = kBlocks * 4 * 0xA80;              // 107520: display lists, 10 blocks x 4 frames x 2688
constexpr u32 kBankBytes = kArrayBytes + kListBytes;
static_assert(u32(kMaxBanks - 1) * kBankBytes <= kBoltBanksSize, "bolt banks don't fit their reserved room");
constexpr gaddr::GameAddr kArrayPtr = gaddr::kLaserBoltArray;            // r13-0x4F30: the records
constexpr gaddr::GameAddr kListPtr{gaddr::kLaserBoltArray.usa, 4};         // r13-0x4F2C: the display lists
constexpr gaddr::GameAddr kFrame{gaddr::kLaserBoltArray.usa, 8};           // r13-0x4F28 (u8): display list frame 0-3 being built
constexpr gaddr::GameAddr kDrawFrame{gaddr::kLaserBoltArray.usa, 9};       // r13-0x4F27 (u8): the frame drawn
constexpr gaddr::GameAddr kMasks = gaddr::kLaserBoltMasks;               // 10 words: bit s of word b = block b's record s in use
constexpr gaddr::GameAddr kLengths{gaddr::kLaserBoltMasks.usa, 0x28};      // 10 u16: each block's display list size (0x7FDF13C0)

struct Bank {
    std::array<u32, kBlocks> masks{};
    std::array<u16, kBlocks> lengths{};
    u32 array = 0, lists = 0;  // guest addresses (bank 0: the game's own, read from kArrayPtr / kListPtr)
};
std::array<Bank, kMaxBanks> s_banks;  // [0] only holds bank 0's values while another bank is in place
int s_count = 1;
int s_in = 0;  // the bank in place now (0 = the game's own)


void save(Bank& b) {
    for (u32 i = 0; i < kBlocks; i++) b.masks[i] = rd32(kMasks + 4 * i), b.lengths[i] = u16(rd16(kLengths + 2 * i));
    b.array = rd32(kArrayPtr), b.lists = rd32(kListPtr);
}
void load(const Bank& b) {
    for (u32 i = 0; i < kBlocks; i++) wr32(kMasks + 4 * i, b.masks[i]), wr16(kLengths + 2 * i, b.lengths[i]);
    wr32(kArrayPtr, b.array), wr32(kListPtr, b.lists);
}
// bank n in place of bank 0 (n != 0), and back
void swapIn(int n) {
    save(s_banks[0]);
    load(s_banks[size_t(n)]);
    s_in = n;
}
void swapOut() {
    save(s_banks[size_t(s_in)]);
    load(s_banks[0]);
    s_in = 0;
}

bool busy(const Bank& b) {
    for (u32 i = 0; i < kBlocks; i++)
        if (b.masks[i] || b.lengths[i]) return true;
    return false;
}
// free records of a bank from block `first` on (bank 0 from the game's memory)
int room(int n, u32 first) {
    int free = 0;
    for (u32 i = first; i < kBlocks; i++) {
        const u32 m = n == 0 ? rd32(kMasks + 4 * i) : s_banks[size_t(n)].masks[i];
        free += 32 - std::popcount(m);
    }
    return free;
}

void resetBanks() {
    for (int n = 1; n < kMaxBanks; n++) {
        Bank& b = s_banks[size_t(n)];
        b.masks.fill(0), b.lengths.fill(0);
        b.array = kBoltBanks + u32(n - 1) * kBankBytes;
        b.lists = b.array + kArrayBytes;
    }
}

// a bank's records in use that the bolt code would choke on (a head or direction that isn't a sane number) are freed
// before its update, with one log line each (crash 2026-12-09 16:23: a bolt's ground impact read guest 0x15 right
// after a QUIT, in an extra bank's update)
bool sane(float v, float lim) { return std::isfinite(v) && std::fabs(v) < lim; }
void dropBad(int n) {
    Bank& b = s_banks[size_t(n)];
    if (!guestPtr(b.array)) return;
    for (u32 blk = 0; blk < kBlocks; blk++) {
        for (u32 s = 0; b.masks[blk] && s < kBolts; s++) {
            if (!(b.masks[blk] & (1u << s))) continue;
            const u32 r = b.array + blk * kBlockBytes + s * kRecord;
            bool ok = true;
            for (u32 i = 0; i < 3; i++)
                ok = ok && sane(bflt(rd32(r + 0x1C + 4 * i)), 1e7f) && sane(bflt(rd32(r + 0x28 + 4 * i)), 2.f);
            if (ok) continue;
            b.masks[blk] &= ~(1u << s);
            logf("gfx", "laser bolts: bank %d block %u slot %u dropped (bad record: flags %02X look %u head %g %g %g)", n, blk,
                 s, rd8(r + 2), rd8(r + 3), double(bflt(rd32(r + 0x1C))), double(bflt(rd32(r + 0x20))),
                 double(bflt(rd32(r + 0x24))));
        }
    }
}

// one more call of LaserBoltsUpdate for every busy extra bank, after the game's own; the frame counter
// the update steps is put back before each so every bank builds and draws the same frame
template <class F>
void eachExtra(Ctx& c, F call) {
    if (s_count <= 1 || s_in != 0) return;
    const Ctx args = c;
    for (int n = 1; n < s_count; n++) {
        dropBad(n);
        if (!busy(s_banks[size_t(n)])) continue;
        c = args;
        swapIn(n);
        call(c);
        swapOut();
    }
}

}  // namespace

Use::Use(bool player) {
    if (s_count <= 1 || s_in != 0) return;
    const u32 first = player ? 0 : 2;
    if (room(0, first) > 0) return;
    int best = 0, bestRoom = 0;
    for (int n = 1; n < s_count; n++)
        if (const int r = room(n, first); r > bestRoom) best = n, bestRoom = r;
    if (best == 0) return;  // (every bank full: the game drops the shot, as it would)
    swapIn(best);
    bank_ = best;
}
Use::~Use() {
    if (bank_ != 0 && s_in == bank_) swapOut();
}

void forEach(const std::function<void(u32)>& fn) {
    if (s_in != 0) return;  // (only inside a fire call)
    for (int n = 0; n < s_count; n++) {
        const u32 array = n == 0 ? rd32(kArrayPtr) : s_banks[size_t(n)].array;
        if (!guestPtr(array)) continue;
        for (u32 blk = 0; blk < kBlocks; blk++) {
            const u32 m = n == 0 ? rd32(kMasks + 4 * blk) : s_banks[size_t(n)].masks[blk];
            for (u32 s = 0; m && s < kBolts; s++)
                if (m & (1u << s)) fn(array + blk * kBlockBytes + s * kRecord);
        }
    }
}

int banks() { return s_count; }

}  // namespace rt::boltpool

namespace rt {
namespace bp = boltpool;

// LaserBoltTexturesInit? 0x7FC6FACC (hle, hooks.txt): every level load, sets up the bolt look textures and allocates
// the game's pool (bank 0). The banks this level: graphics.json effect_limits.
void hle_LaserBoltTexturesInit(Ctx& c) {
    gfn::LaserBoltTexturesInit_orig(c);
    bp::resetBanks();
    bp::s_in = 0;
    bp::s_count = std::clamp(int(std::lround(gfxsettings::effectLimits())), 1, bp::kMaxBanks);
    logf("gfx", "laser bolts: %d bank(s), %d bolts (AI %d)", bp::s_count, bp::s_count * 320, bp::s_count * 256);
}
// LaserBoltsClear 0x7FC6FD54 (hle): every bolt gone (level start / reset)
void hle_LaserBoltsClear(Ctx& c) {
    gfn::LaserBoltsClear_orig(c);
    if (bp::s_in == 0) bp::resetBanks();
}
// LaserBoltsFree 0x7FC6FCA4 (hle): the level's end; the banks go with it
void hle_LaserBoltsFree(Ctx& c) {
    gfn::LaserBoltsFree_orig(c);
    bp::resetBanks();
    bp::s_count = 1;
}
// LaserBoltsUpdate? 0x7FC6EA40 (hle; dt f1): moves every bolt, builds this frame's display lists and steps the frame
// counter (0-3)
void hle_LaserBoltsUpdate(Ctx& c) {
    // the level being left (game object +0x21A: a QUIT; the level still runs frames while it fades out): the extra
    // banks' bolts go at once, as the game's own go with the level (crash 2026-12-09 16:23, 0.7 s after a QUIT)
    if (bp::s_count > 1 && bp::s_in == 0 && rd8(gaddr::kGameObject + 0x21A) != 0) bp::resetBanks();
    const u8 frame = u8(rd8(bp::kFrame));
    const Ctx args = c;
    gfn::LaserBoltsUpdate_orig(c);
    const u8 next = u8(rd8(bp::kFrame)), drawn = u8(rd8(bp::kDrawFrame));
    // the extra banks' updates run on c itself, never on a copy: an interrupt taken inside one (the audio callback)
    // saves and restores the fiber's own Ctx, so a copy came back with the handler's registers (crashes 2026-12-09
    // 16:33 and 16:36 on Hoth: OSSetCurrentContext(5) after salCallback, taken in an extra bank's LaserBoltListBuild)
    const Ctx after = c;
    c = args;
    bp::eachExtra(c, [&](Ctx& x) {
        wr8(bp::kFrame, frame);
        gfn::LaserBoltsUpdate_orig(x);
    });
    c = after;
    wr8(bp::kFrame, next), wr8(bp::kDrawFrame, drawn);
}
// LaserFlashListsDraw? 0x7FC6FA54 (hle; only caller LaserBoltsDraw? 0x7FC6ED24, right after its loop of
// GXCallDisplayList over bank 0's 10 blocks, with the bolts' GX state still set): the extra banks' lists of the
// frame drawn go first, the same way; then the game's own (5 object lists of laser flashes)
void hle_LaserFlashListsDraw(Ctx& c) {
    if (bp::s_count > 1 && bp::s_in == 0) {
        const u32 frame = rd8(bp::kDrawFrame) & 3;
        for (int n = 1; n < bp::s_count; n++) {
            const bp::Bank& b = bp::s_banks[size_t(n)];
            for (u32 blk = 0; blk < bp::kBlocks; blk++) {
                if (!b.lengths[blk]) continue;
                ::rt::control::guestCall(c, gfn::GXCallDisplayList, b.lists + blk * 4 * 0xA80 + frame * 0xA80, b.lengths[blk]);
            }
        }
    }
    gfn::LaserFlashListsDraw_orig(c);
}
// AiIonBoltFire? 0x7FC6EF8C (hle): ion bolts (Star Destroyer guns, turrets, ~25 fire functions; own slot search from
// block 2) and LaserBoltFireAt? 0x7FC6F2EC (hle; LaserBoltSlotAlloc(0) + LaserBoltSetup, from 7FC7DE60)
void hle_BoltFire(Ctx& c);  // (hle_game.cpp)
void hle_AiIonBoltFire(Ctx& c) {
    skins::boltFromSkin(c.r[6], c.r[3]);           // (a skinned owner's bolt: from its skin's muzzle)
    if (hardpoints::muzzleCatch(c.r[3])) return;  // (a swapped gun's shot: its launch goes from here instead)
    // (matrix r3, look r4, damage r5, owner r6, player r7; f1 width, f2 length, f3 speed, f4 the shooter's speed, f5):
    // the player's charged ion shot (YWingIonCannonFire? 7FC67590, BWing 7FC4E2F4, T-16 7FC5BE18) from a craft whose
    // file says "IonGlow": false goes out as a plain player bolt through LaserBoltFire (same args, f6/f7 the
    // config's accel/max), so no WPNIonRearFX ball (the Ship Gallery's weapon.launch "ion" bolt)
    if ((c.r[4] & 0xFF) == 2 && (c.r[7] & 0xFF) != 0) {
        const u32 craft = rd32(GA(0x7FDEFE14u));  // (the player's craft, as ChargedShotParams reads it)
        float accel = 0, max = 0;
        int look = 2;
        if (guestPtr(craft) && c.r[6] == rd32(craft + 0x14) && objects::plainIon(craft, &accel, &max, &look)) {
            c.f[6] = c.ps1[6] = rsingle(accel), c.f[7] = c.ps1[7] = rsingle(max);
            c.r[4] = u32(look);  // (2, or its IonColour look)
            lua::player::nextFireIs(lua::player::kFireIon);  // (weapon_fire says "ion", not LaserBoltFire's "laser")
            hle_BoltFire(c);
            return;
        }
    }
    objects::aiIonBoltArgs(c);  // (one object's own bolt numbers and look: stats.set_object, Extra Guns' turrets)
    // (most callers are plain lasers: blockade runner red, Home One pink, SD small gun green; only look 2 is an ion shot)
    const int kind = (c.r[4] & 0xFF) == 2 ? lua::player::kFireIon : lua::player::kFireLaser;
    if (lua::player::weaponsOff(c.r[6], kind))  // (world.set_weapons_on; no caller reads r3; no flash)
        return objects::blockedShot(c.r[3]);
    lua::player::noteFire(c.r[6], c.r[3], (c.r[7] & 0xFF) != 0, kind);  // ("weapon_fire", API 2.0 G14)
    bp::Use bank(false);
    gfn::AiIonBoltFire_orig(c);
}
void hle_LaserBoltFireAt(Ctx& c) {
    distantfire::noteShot(c);  // ("distant_fire": the background battles' guns, its only caller; distant_fire.cpp)
    bp::Use bank(false);
    gfn::LaserBoltFireAt_orig(c);
}

}  // namespace rt
