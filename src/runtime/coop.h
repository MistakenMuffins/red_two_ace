// Online co-op (coop.cpp): two players' games fly the same mission together.
#pragma once
#include "ctx.h"

namespace rt::coop {

void frame(Ctx& c, bool cinematic);  // every frame of the game (hle_GameFrameDelta)
bool isPartner(u32 craft);              // the partner's craft (its own game decides when it goes down)

}  // namespace rt::coop
