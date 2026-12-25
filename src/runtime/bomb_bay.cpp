// The Y-wing's bomb weapon on a craft with no secondary: see bomb_bay.h.
#include "bomb_bay.h"

#include "camera_api.h"

#include "control.h"
#include "craft_swap.h"
#include "custom_sound.h"
#include "game_addrs.h"
#include "game_funcs.h"
#include "objects.h"
#include "runtime.h"

#include <algorithm>
#include <cmath>
#include <string>

namespace rt::bombbay {
namespace {
constexpr u32 kBlockSize = 0x530;          // the Y-wing's block: craft +0xA14 .. +0xF44
constexpr u32 kYWingLauncher = 0x7FDC8858; // its launcher table (block +0x524): +0x14 drop point, +0x18 drop sound
constexpr u32 kSlot = 3;                   // the Y-wing's bomb slot (the HUD draws its icon by it): config +0x148 speed,
                                           // +0x158 count, +0x16C damage, +0x180 blast radius
constexpr u32 kTieFighter = 8;             // craft +0x368

struct Bay {
    u32 craft = 0, handle = 0, block = 0;
    bool reset = true;  // made again at the craft's next fire frame (a new craft, a respawn's weapon reset)
    double regenT = 0;  // AmmoRegen's timer
};
Bay s_bay;  // the player craft's (game thread only)

// The Y-wing's base data pack, streamed in beside the craft's own: its HUD art (plSecondary: the secondary box's bomb
// icon) and its bomb sight's texture. A craft swap loads one craft's packs (CraftReadAhead 7FC44664), so a TIE
// has neither. Kept while a craft with the bomb block is flown; freed on a swap, a variant change or the mission's end
constexpr int kYWing = 5;                      // craft index (PlayerCraftFileName? 7FC445BC: "ywing")
// (the game's own alias: StreamFileLoad looks the alias up in its table of the packs it knows, [r13-0x4AF0], 0x2C a
// pack, and uses the entry it lands on; 2026-12-15: an alias of our own matched none, it took the entry past the
// table's end and the loader asked HeapAlloc for ~4 GB, a crash on its fiber 7FD5B6E0. A swap to the Y-wing itself
// finds it in, or loads it again after frame() freed it)
constexpr const char* kPackAlias = "pl_ywing_base";
constexpr int kPackTimeout = 600;              // frames: no pack by then, the bombs without the art
enum class Art { None, Loading, Ready, Failed };
Art s_art = Art::None;
int s_artFrames = 0;

// The pack's path (plCraft/<name>_base, +0) and alias (+0x40) in a block of the game's heap (ObjectNew), kept until the
// pack is freed: the loader thread works on after StreamFileLoad returns, so not in guest stack scratch
constexpr u32 kNamesSize = 0x60, kAliasAt = 0x40;
u32 s_names = 0;
u32 putString(u32 at, const char* text) {
    u32 k = 0;
    for (; text[k]; k++) wr8(at + k, u8(text[k]));
    wr8(at + k, 0);
    return at;
}
bool packReady(Ctx& c) {
    return s_names && s32(::rt::control::guestCall(c, gfn::StreamFileReady, {s_names + kAliasAt})) > 0;
}

u32 cfgOf(u32 craft) {
    const u32 cfg = rd32(craft + 0x37C);
    return guestPtr(cfg) ? cfg : 0;
}

// the block's launcher entry (+0x524 table: +0x08 sight on, +0x0C sight off, +0x10 draw) called with (block, r4, r5)
void launcherCall(Ctx& c, u32 block, u32 entry, u32 r4 = 0, u32 r5 = 0) {
    const u32 launcher = rd32(block + 0x524);
    if (const GuestFn fn = guestPtr(launcher) ? lookupFn(rd32(launcher + entry)) : nullptr; fn)
        ::rt::control::guestCall(c, fn, {block, r4, r5});
}
// the sight's texture (block +0x340 +0xC8) comes from the Y-wing's data pack: none loaded, no sight (switching it on or
// drawing it without one crashed in 7FC69634)
bool sightReady(u32 block) { return block && s_art == Art::Ready && rd32(block + 0x340 + 0xC8) != 0; }
}  // namespace

void sightOn(Ctx& c, u32 craft, bool on) {
    if (const u32 block = blockOf(craft); sightReady(block)) launcherCall(c, block, on ? 0x08 : 0x0C);
}
void draw(Ctx& c, u32 craft, u32 r4) {
    if (const u32 block = blockOf(craft); sightReady(block)) launcherCall(c, block, 0x10, r4, 0);
}

// the Y-wing's art (see s_art): true once it is in (or never will be), the block can be made then (its sight takes its
// texture at WeaponInit); the HUD's craft setup is run again so its secondary box takes the bomb icon
bool artReady(Ctx& c) {
    switch (s_art) {
        case Art::Ready:
        case Art::Failed: return true;
        case Art::None: {
            s_artFrames = 0;
            if (packReady(c)) break;  // (still in from before)
            if (!s_names) s_names = ::rt::control::guestCall(c, gfn::ObjectNew, kNamesSize);
            const u32 name = ::rt::control::guestCall(c, gfn::PlayerCraftFileName, {u32(kYWing)});
            if (!guestPtr(name) || !guestPtr(s_names)) {
                s_art = Art::Failed;
                return true;
            }
            std::string path = "plCraft/";
            for (u32 k = 0; k < 32 && rd8(name + k); k++) path += char(rd8(name + k));
            path += "_base";
            if (path.size() >= kAliasAt) path.resize(kAliasAt - 1);
            putString(s_names, path.c_str());
            putString(s_names + kAliasAt, kPackAlias);
            ::rt::control::guestCall(c, gfn::StreamFileLoad, {s_names, s_names + kAliasAt, 0});
            s_art = Art::Loading;
            logf("bombbay", "loading the Y-wing's art (%s)", path.c_str());
            return false;
        }
        case Art::Loading:
            if (packReady(c)) break;
            if (++s_artFrames >= kPackTimeout) {
                s_art = Art::Failed;
                logf("bombbay", "the Y-wing's art did not load in %d frames: bombs without the HUD icon and sight", kPackTimeout);
                return true;
            }
            return false;
    }
    s_art = Art::Ready;
    ::rt::control::guestCall(c, gfn::HudCraftSymbols, {u32(gaddr::kHud)});
    logf("bombbay", "the Y-wing's art is in after %d frames (HUD secondary box %d)", s_artFrames, s32(rd32(gaddr::kHud + 0xB9C)));
    return true;
}

void frame(Ctx& c) {
    if (s_art == Art::None) return;
    const u32 craft = rd32(gaddr::kPlayer);
    if (guestPtr(craft) && wanted(craft) && !craftswap::busy() && rd32(gaddr::kGameState) != 3) return;
    // (no longer flown: the block's sight points into the pack, so it is made again with it next time)
    s_bay.reset = true;
    const bool in = packReady(c);
    if (in) ::rt::control::guestCall(c, gfn::StreamFileFree, {s_names + kAliasAt});
    // (its names go once the pack is freed; one still loading keeps them, so the next artReady finds it in. At the
    // mission's end the level's heap goes with them)
    if (in && rd32(gaddr::kGameState) != 3) ::rt::control::guestCall(c, gfn::ObjectDelete_7FC0D508, s_names);
    if (in || rd32(gaddr::kGameState) == 3) s_names = 0;
    // a variant change with no load (the same TIE): the HUD set up again without the bomb box
    if (in && guestPtr(craft) && !craftswap::busy()) ::rt::control::guestCall(c, gfn::HudCraftSymbols, {u32(gaddr::kHud)});
    s_art = Art::None;
    logf("bombbay", "the Y-wing's art freed");
}

// the block made (again) for the craft: zeroed, the Y-wing's launcher, the file's numbers through the game's WeaponInit
void make(Ctx& c, u32 craft) {
    const objects::OwnWeapons own = objects::ownWeapons(craft);
    const objects::SecondaryExtras ex = objects::secondaryExtras(craft);
    const u32 cfg = cfgOf(craft);
    if (!cfg) return;
    if (s_bay.block && s_bay.craft != craft) ::rt::control::guestCall(c, gfn::ObjectDelete_7FC0D508, s_bay.block);
    if (s_bay.craft != craft || !s_bay.block) s_bay.block = ::rt::control::guestCall(c, gfn::ObjectNew, kBlockSize);
    const u32 block = s_bay.block;
    if (!guestPtr(block)) {
        s_bay.block = 0;
        return;
    }
    for (u32 k = 0; k < kBlockSize; k += 4) wr32(block + k, 0);
    wr32(block + 0x524, kYWingLauncher);
    wr32(block + 0x52C, 0xFFFFFFFFu);
    const int count = own.secondaryAmmo < 0 ? 99 : std::clamp(own.secondaryAmmo, 0, 999);
    wr32(cfg + 0x14C + 4 * kSlot, u32(count));
    wr32(cfg + 0x160 + 4 * kSlot, u32(s32(std::lround(std::max(0.0, own.secondaryDamage)))));
    // the Y-wing's bomb numbers where the craft's config has none (the drop, its sight's fall line and the charge read
    // them): its speed (+0x13C), fuse (+0x184) and charge time (+0x188), and its blast radius unless the file has one.
    // Only the bomb code reads these (a TIE's config has no secondary)
    if (const u32 yw = objects::craftConfigOf(5); yw) {
        wr32(cfg + 0x13C + 4 * kSlot, rd32(yw + 0x13C + 4 * kSlot));
        wr32(cfg + 0x184, rd32(yw + 0x184));
        wr32(cfg + 0x188, rd32(yw + 0x188));
        wr32(cfg + 0x174 + 4 * kSlot, rd32(yw + 0x174 + 4 * kSlot));
    }
    if (ex.radius > 0) wrf(cfg + 0x174 + 4 * kSlot, ex.radius);
    ::rt::control::guestCall(c, gfn::WeaponInit, {block, craft, kSlot});
    ::rt::control::guestCall(c, gfn::SecondaryReset, {block, craft});
    s_bay.craft = craft, s_bay.handle = rd32(craft + 0x14), s_bay.reset = false, s_bay.regenT = 0;
    // the craft's weapons are on (interface +0xE0 byte: the off count, PLAYERcraftYWing::vt364? / vt368?): the sight too
    if (!rd8(craft + 0xE0) && sightReady(block)) launcherCall(c, block, 0x08);
    logf("bombbay", "craft %08X: the Y-wing's bomb weapon at %08X (%d bombs, damage %.0f, radius %.0f, one back every %.1f s)", craft,
         block, count, own.secondaryDamage, ex.radius, own.secondaryRegen);
}

void regen(u32 craft, double dt) {
    const u32 block = blockOf(craft);
    if (!block || !std::isfinite(dt) || dt <= 0) return;
    const double every = objects::ownWeapons(craft).secondaryRegen;
    const s32 have = s32(rd32(block)), max = s32(rd32(block + 4));
    if (every <= 0 || have < 0 || have >= max) {
        s_bay.regenT = 0;
        return;
    }
    if ((s_bay.regenT += std::min(dt, 0.1)) < every) return;
    s_bay.regenT -= every;
    wr32(block, u32(have + 1));
}

void noteReset(u32 craft) {
    if (craft == s_bay.craft) s_bay.reset = true;
}

bool wanted(u32 craft) {
    if (!guestPtr(craft) || rd32(craft + 0x368) != kTieFighter) return false;
    return objects::ownWeapons(craft).secondary == objects::Fires::Bomb;
}

u32 blockOf(u32 craft) {
    return craft && craft == s_bay.craft && !s_bay.reset && rd32(craft + 0x14) == s_bay.handle ? s_bay.block : 0;
}

void exitView(Ctx& c, u32 craft) {
    const u32 block = blockOf(craft);
    if (block && rd8(block + 0x14)) ::rt::control::guestCall(c, gfn::BombViewExit, block);
}
}  // namespace rt::bombbay

namespace rt {

// PLAYERcraftTie::FireLasers (vt +0x370, craft r3, dt f1): the TIE's lasers, then (a TIE with the game's bomb weapon) its
// secondary as the Y-wing's FireLasers runs it: slot 0-3 -> CraftFireSecondary?, then SecondaryFrameUpdate?
void hle_TieFireLasers(Ctx& c) {
    const u32 craft = c.r[3];
    const double dt = c.f[1];  // (its argument: the frame's time)
    ORIG(TieFireLasers)(c);
    if (craft != rd32(gaddr::kPlayer) || !bombbay::wanted(craft)) return;
    if (!bombbay::blockOf(craft)) {
        if (!bombbay::artReady(c)) return;  // (a moment after the swap: then the block, with its sight)
        bombbay::make(c, craft);
    }
    const u32 block = bombbay::blockOf(craft);
    if (!block) return;
    if (rd32(gaddr::kGameState) == 0) bombbay::regen(craft, dt);
    if (rd32(block + 0x520) <= 3) ::rt::control::guestCall(c, gfn::CraftFireSecondary, {block, craft});
    ::rt::control::guestCall(c, gfn::SecondaryFrameUpdate, {block, craft});
}

// PLAYERcraft*::vt320 (craft r3, view r4), the base craft's view setup for the view kind the Y-wing makes its bomb view:
// a craft with the game's bomb weapon gets the Y-wing's (PLAYERcraftYWing::BombViewEnter?, view mode 0x27)
void hle_CraftBombViewDefault(Ctx& c) {
    if (bombbay::blockOf(c.r[3])) {
        ::rt::control::guestCall(c, gfn::PLAYERcraftYWing_BombViewEnter, {c.r[3], c.r[4]});
        return;
    }
    ORIG(CraftBombViewDefault)(c);
}

// PLAYERcraftYWing::BombDropPoint? (launcher +0x14: block r3, out matrix r4, craft r5): the Y-wing takes its model's bomb
// bay nodes; another craft (no such nodes) drops from its middle moved by its bomb file's DropOffset (right, up, forward)
void hle_YWingBombDropPoint(Ctx& c) {
    const u32 block = c.r[3], out = c.r[4], craft = c.r[5];
    if (!guestPtr(craft) || bombbay::blockOf(craft) != block) {
        ORIG(YWingBombDropPoint)(c);
        return;
    }
    for (u32 k = 0; k < 0x30; k += 4) wr32(out + k, rd32(craft + 0x84 + k));  // (rows, position +0x24)
    const objects::OwnWeapons own = objects::ownWeapons(craft);
    // (its bomb file's DropOffset, right / up / forward; the rows: +0x84 points left, +0x90 up, +0x9C forward)
    for (u32 k = 0; k < 3; k++)
        wrf(out + 0x24 + 4 * k, double(pkf(craft + 0xA8 + 4 * k)) - own.dropOffset[0] * pkf(craft + 0x84 + 4 * k) +
                                    own.dropOffset[1] * pkf(craft + 0x90 + 4 * k) + own.dropOffset[2] * pkf(craft + 0x9C + 4 * k));
}

// PLAYERcraftYWing::BombDropped? (launcher +0x18: block r3): the drop's sound (58 / 59 inside / outside, 60 / 61 the
// other bay). A craft whose bomb file has a LaunchSound plays that instead (LaunchSoundCockpit in the cockpit view)
void hle_YWingBombDropSound(Ctx& c) {
    const u32 craft = rd32(gaddr::kPlayer);
    if (guestPtr(craft) && bombbay::blockOf(craft) == c.r[3]) {
        const objects::OwnWeapons own = objects::ownWeapons(craft);
        if (const std::string& snd = cam::cockpitView() ? own.secondarySoundCockpit : own.secondarySound; !snd.empty()) {
            csound::play(snd);
            return;
        }
    }
    ORIG(YWingBombDropSound)(c);
}

// PLAYERWeapons::Reset? (weapons interface craft +0xE0 r3): a craft's weapons set up again (its vt +0x35C: a new craft, a
// respawn): the bomb block is made again at its next fire frame
void hle_WeaponsIfaceReset(Ctx& c) {
    bombbay::noteReset(c.r[3] - 0xE0);
    ORIG(WeaponsIfaceReset)(c);
}

// The weapons interface's questions (craft +0xE0 r3; the HUD's secondary box, HUD part C 7FCCDAC8) answered from the bomb
// block as the Y-wing answers them from its own: the count (vt +0x18), the slot (+0x20), the bomb charge (+0x58)
//
// PLAYERcraft*::vt6C? (interface +0x18): the base craft's count, 0
void hle_CraftSecondaryCountDefault(Ctx& c) {
    if (const u32 block = bombbay::blockOf(c.r[3] - 0xE0); block) {
        c.r[3] = rd32(block);
        return;
    }
    ORIG(CraftSecondaryCountDefault)(c);
}
// PLAYERcraftTie::WeaponSlot? (craft r3): the slot of its laser block (+0x874 +0x520)
void hle_TieWeaponSlot(Ctx& c) {
    if (const u32 block = bombbay::blockOf(c.r[3]); block) {
        c.r[3] = rd32(block + 0x520);
        return;
    }
    ORIG(TieWeaponSlot)(c);
}
// PLAYERcraft*::vtAC? (interface +0x58): the base craft's charge, a constant; the Y-wing's is its block's charge time
// (+0x518) over the config's (+0x188, the Y-wing's copied by make), at most 1 (PLAYERcraftYWing 7FC66B60)
void hle_CraftChargeDefault(Ctx& c) {
    if (const u32 block = bombbay::blockOf(c.r[3] - 0xE0); block) {
        const u32 cfg = rd32(c.r[3] - 0xE0 + 0x37C);
        const double full = guestPtr(cfg) ? double(pkf(cfg + 0x188)) : 0.0;
        const double t = full > 0.0 ? double(pkf(block + 0x518)) / full : 1.0;
        c.f[1] = c.ps1[1] = rsingle(std::min(t, 1.0));
        return;
    }
    ORIG(CraftChargeDefault)(c);
}
// PLAYERcraftTie::Draw? (vt +0xA4 through the interface, craft r3, r4): its laser block's draw, then the interface's;
// the Y-wing's (7FC67D58) draws its secondary block the same way (launcher +0x10 7FC39B88: the bomb sight, pass r5 0)
void hle_TieDrawWeapons(Ctx& c) {
    const u32 craft = c.r[3], r4 = c.r[4];
    ORIG(TieDrawWeapons)(c);
    bombbay::draw(c, craft, r4);
}
// PLAYERcraftTie::WeaponsOn? / WeaponsOff? (vt +0x364 / +0x368, craft r3): its laser block's launcher +0x08 / +0x0C and
// the off count (craft +0xE0); the Y-wing's (7FC67B18 / 7FC67B5C) switch its secondary block's bomb sight the same way
void hle_TieWeaponsOn(Ctx& c) {
    const u32 craft = c.r[3];
    ORIG(TieWeaponsOn)(c);
    bombbay::sightOn(c, craft, true);
}
void hle_TieWeaponsOff(Ctx& c) {
    const u32 craft = c.r[3];
    ORIG(TieWeaponsOff)(c);
    bombbay::sightOn(c, craft, false);
}
}  // namespace rt
