// The scene player's hook: cutscene voice lines that finish, and the instant skip. See scene_voice_hold.h.
#include "scene_voice_hold.h"
#include "control.h"
#include "game_addrs.h"

#include "game_funcs.h"
#include "settings.h"

namespace rt {
namespace {
// The scene player's block (ScenePlayerUpdate: lis 0x7FE2, addi -0x3C90). Decoded 2026-12-06 from
// ScenePlayerUpdate, SceneLoad 7FD53B68 and ScenePlay 7FD52A58.
constexpr gaddr::GameAddr kScene{0x7FE1C370u};
constexpr gaddr::GameAddr kSceneActive = kScene + 0x59;     // u8: a scene is loaded (ScenePlay sets it, SceneStop clears it)
constexpr gaddr::GameAddr kScenePaused = kScene + 0x5A;     // u8: set = the player does not advance
constexpr gaddr::GameAddr kSceneIndex = kScene + 0xA0;      // s32: the scene's number in the level (lNN/PPcCC)
constexpr gaddr::GameAddr kSceneEnded = kScene + 0xBC;      // u8: 1 once the scene ended (time ran out, or skipped)
constexpr gaddr::GameAddr kSceneSkipped = kScene + 0xCC;    // u8: skipped: SceneTeardown 7FD52C78 stops its voice lines
constexpr gaddr::GameAddr kSceneLength = kScene + 0xDC;     // f32: scene length
constexpr gaddr::GameAddr kSceneTime = kScene + 0xE0;       // f32: scene time, += frame time x the r2-0x3754 constant
constexpr gaddr::GameAddr kSceneSkipUsed = kScene + 0x102;  // u8: the game's skip was taken (once per scene)
constexpr gaddr::GameAddr kTimeScale{0x8009B2CCu};  // that constant (lfs f1, -0x3754(r2) on the USA disc)
constexpr u32 kCategoryCutscene = 3;            // VoiceEnqueue category of the scene's voice events (SceneVoiceEvent?)
constexpr double kMaxHoldSecs = 5.0;

double s_held = 0.0;  // seconds held on this scene's last frame



bool cutsceneVoiceOn(Ctx& c) {
    return (::rt::control::guestCall(c, gfn::VoiceQueueBusy, kCategoryCutscene) & 0xFF) ||
           (::rt::control::guestCall(c, gfn::VoiceQueueHasCategory, kCategoryCutscene) & 0xFF);
}
}  // namespace

bool scenePlaying() { return rd8(kSceneActive) && !rd8(kSceneEnded); }

// ScenePlayerUpdate 0x7FD541FC (frame time f1) -> r3: advances the scene; at time >= length it calls the end
// callback (+0xEC) and sets +0xBC.
void hle_ScenePlayerUpdate(Ctx& c) {
    // The instant skip: the game's own skip (SceneSkipAllowed answers yes while armed, hle_game.cpp) ends the
    // scene in this call. Once it was taken (a scene with a fade lead runs on), the clock goes to the end.
    if (sceneSkipArmed() && scenePlaying() && !rd8(kScenePaused)) {
        const bool afterFade = rd8(kSceneSkipUsed) != 0;
        logf("skip", "scene %d: ending it now (time %.2f of %.2f%s)", s32(rd32(kSceneIndex)), rdf(kSceneTime),
             rdf(kSceneLength), afterFade ? ", after its fade lead" : "");
        wr8(kSceneSkipped, 1);
        if (afterFade) wr32(kSceneTime, rd32(kSceneLength));
        s_held = 0.0;
        gfn::ScenePlayerUpdate_orig(c);
        return;
    }
    // Voice lines that finish: while this step would end the scene and a cutscene line is still on, the game's
    // body runs with frame time 0 (the scene keeps drawing its last shot). (Until 2026-12-06 this tested
    // +0x59 the wrong way round, as a halt flag, so it never held.)
    const double dt = c.f[1];
    bool hold = false;
    if (settings::get().cutsceneVoiceHold && !cinematicSkip() && dt > 0.0 && scenePlaying() &&
        !rd8(kScenePaused)) {
        const double step = double(rdf(kTimeScale)) * dt;
        const double t = rdf(kSceneTime), len = rdf(kSceneLength);
        if (t + step >= len && s_held < kMaxHoldSecs && cutsceneVoiceOn(c)) hold = true;
    }
    if (hold) {
        if (s_held == 0.0) logf("scene", "holding the last frame for its voice line (time %.2f of %.2f)",
                                rdf(kSceneTime), rdf(kSceneLength));
        s_held += dt;
        c.f[1] = 0.0;
        gfn::ScenePlayerUpdate_orig(c);
        return;
    }
    if (s_held > 0.0) {
        logf("scene", "voice line done: held %.2f s%s", s_held, s_held >= kMaxHoldSecs ? " (limit)" : "");
        s_held = 0.0;
    }
    gfn::ScenePlayerUpdate_orig(c);
}
}  // namespace rt
