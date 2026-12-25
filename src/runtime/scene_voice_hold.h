// The scene player's hook (ScenePlayerUpdate 0x7FD541FC): cutscene voice lines that finish, and the
// instant cutscene skip.
//
// Let cutscene voice lines finish (settings cutsceneVoiceHold, F1 > Gameplay > CINEMATICS).
// Original game bug: the scene player ends a cutscene when its clock (scene block +0xE0) reaches the
// scene's length (+0xDC) and never looks at the voice lines it queued. Battle of Endor packs its lines
// so tight that the last one is cut (cutscene 2, l09/01c01: about 0.05 s to spare). The hook holds the
// scene on its last frame (frame time 0) while a cutscene line (voice category 3) is playing or queued,
// at most kMaxHoldSecs, then lets the scene end as it always did.
// Doc: API\research\original-bugs\ORIGINAL-BUGS.md (J4).
//
// Instant skip (settings skipCutscenes, B pressed once; hle_game.cpp arms it): while armed, every scene
// the player runs ends at once through the game's own skip (the one it offers for scenes seen before):
// SceneSkipAllowed answers yes, the scene ends this frame, its end script and end callback run, and its
// queued voice lines stop. A scene whose end callback asked for a fade lead (SceneSetFadeLead) takes the
// game's fade branch first; its clock is then put at its end, so it ends on the next frame.
// Doc: API\research\cutscene-skip\CUTSCENE-SKIP.md.
#pragma once

#include "runtime.h"

namespace rt {
void hle_ScenePlayerUpdate(Ctx& c);
bool scenePlaying();    // a scene-player cutscene is running (loaded, not ended)
bool sceneSkipArmed();  // hle_game.cpp: the player asked to skip; scenes end at once until play resumes
}  // namespace rt
