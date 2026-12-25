// The pause menu's emblem (thread "Swap the pause screen emblem natively", 2026-12-14; Lua pause.set_emblem): a model
// file in place of the Rebel insignia, made into a game model (native_model.h) that keeps RebelsymbolPause's own
// materials and node, so the game draws it exactly like its own: the gold, the movie on its face, the light, the turn.
// research\pause-medal\PAUSE-MEDAL.md and NATIVE-MODEL.md.
//
// How the game shows its emblem:
//   PauseMenuOpen 7FCDADEC loads data.dat "pauseMenu" (the insignia, its texture pool, the gold cube eMapGold), makes
//   the model RebelsymbolPause (ModelCreate 7FC10390 -> pause state 0x7FDF7E98 +0x134, ModelSetFlags? 7FC10804(h,
//   0x10080, 0), ModelPoseUpdateHandle? 7FC11AA0(h)); PauseMenuDraw 7FCDA190 draws +0x134 (55 degree camera, 17.27
//   away, sway and the half turn on open); PauseUpdate plays a random clip on every material with flag 0x40000;
//   PauseMenuClose 7FCDAFE0 ModelFrees +0x134, then unloads "pauseMenu".
// What this file adds (hle PauseMenuOpen / PauseMenuClose, hooks.txt):
//   open, after the game's, with an emblem set: a pack "<kName>/<kName>_su / _ge / _si" registered (level_assets.h
//   registerFiles; _su and _si as the disc has RebelsymbolPause's, _ge from the model file), made like the game makes
//   its own, the Rebel one freed and ours put at +0x134. Nothing works out (no file, too big): the game's emblem stays
//   (logged once a model).
//   close, after the game's (it freed +0x134): our pack unloaded. (A level that ends while paused: LevelUnload's.)
// Materials: a glTF material named "movie" (or "redmovie") = the insignia's face: the movie in the pause (uvs 0..1 over
// the face, u falling with x and v rising with y as on the original); every other = its rim ("egde").
// Game thread.
#pragma once
#include "ctx.h"

#include <string>

namespace rt::pauseemblem {

struct Emblem {
    std::string model;  // a model name (objects\models\<model>.glb, a mod's too); "" = the game's own
    bool fit = true;    // centred and scaled to the Rebel insignia's width and height (its depth by the same scale)
};
// Takes effect at the next pause (or the next time the menu opens).
void set(const Emblem& e);
const Emblem& get();

}  // namespace rt::pauseemblem
