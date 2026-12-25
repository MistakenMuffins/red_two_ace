// Laser bolt pool banks (thread "Raise effect pool and bolt cap limits", 2026-12-09). The game has room for 320
// laser bolts: 10 blocks of 32 (LaserBoltTexturesInit? 7FC6FACC allocates them, masks 0x7FDF1398), and its AI fire
// (LaserBoltSlotAlloc 7FC6DC88, AiIonBoltFire? 7FC6EF8C) only uses blocks 2-9: 256 AI bolts. When they are all flying
// a new shot is simply not fired, so big battles go quiet. Instead of rewriting the bolt code, the pool gets extra
// banks: copies of the game's 10 blocks (bolt records + display lists) in reserved memory (runtime.h kBoltBanks). The
// game's code runs on one bank at a time: before a call, that bank's masks, list lengths and pointers are put where
// the game keeps bank 0's, and put back after.
//   update (LaserBoltsUpdate? 7FC6EA40): once per bank in use; draw: LaserBoltsDraw? 7FC6ED24 calls bank 0's lists,
//     the extra banks' are called right after (hle LaserFlashListsDraw? 7FC6FA54)
//   fire (LaserBoltFire, AiLaserBoltFire, AiIonBoltFire?, LaserBoltFireAt? 7FC6F2EC): in bank 0 while it has room, else
//     in the bank with the most room (Use below)
// Banks: graphics.json effect_limits (1, 2, 4, 8) at each level load: 320, 640, 1280 or 2560 bolts (AI: 256 a bank).
// Not in save states (the reserved memory isn't saved): extra banks' bolts in flight when a state loads keep flying
// until they end. API\research\effect-limits\EFFECT-LIMITS.md.
#pragma once
#include "ctx.h"

#include <functional>

namespace rt::boltpool {

// For one fire call: picks the bank the bolt goes in (player: any block; AI: blocks 2-9, as the game) and puts it in
// place of bank 0 until the end of the scope.
class Use {
public:
    explicit Use(bool player);
    ~Use();
    Use(const Use&) = delete;
    Use& operator=(const Use&) = delete;

private:
    int bank_ = 0;
};

// Every bolt in use in every bank: fn(record address) (0x74-byte record, LaserBoltSetup 7FC6DF58). Guest thread.
void forEach(const std::function<void(u32)>& fn);

int banks();  // banks this level (1 = the game's own pool)

}  // namespace rt::boltpool
