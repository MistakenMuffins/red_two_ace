// Named addresses of the game's memory and code that our C++ reads, writes or compares
// (the naming thread, 2026-11-30). One place for each address: use gaddr::kMainMode instead
// of 0x7FDE8254 (USA addresses; each one turns into the running release's, GameAddr below). Functions have their own names in game_funcs.h (gfn::). "?" in a comment =
// guess. Sources: API\research\*, MENU-SYSTEM.md, the comments where each was first used.
#pragma once

#include "runtime.h"

#include <type_traits>

namespace rt::gaddr {

// A game address by its USA (GSWE64) value: used as a u32 it is the same thing's address in the release being run
// (regionAddr, as runtime.h's GA()), so rd32(gaddr::kMainMode) is right on every disc; .usa is the USA value. Not a
// compile-time constant on purpose, and not for printf-style arguments (the copy constructor makes passing one there
// an error instead of the USA value): write u32(gaddr::kX).
struct GameAddr {
    u32 usa;
    u32 off = 0;  // a field at that address: GameAddr{0x7FDE9AD0, 0x3418} = the release's 0x7FDE9AD0 + 0x3418
    constexpr GameAddr(u32 a, u32 o = 0) : usa(a), off(o) {}
    constexpr GameAddr(const GameAddr& o) : usa(o.usa), off(o.off) {}
    // A field (off != 0) is where the release keeps it: the map's entry for the field's own address when it has one
    // (structures differ between releases: the European and Japanese game object has a word more at +0x22C), else
    // the base's counterpart + off. tools/region_match.py lists the fields written as name + offset.
    operator u32() const {
        if (!usa) return off;  // (0: none, in tables)
        u32 here;
        if (off && regionAddrKnown(usa + off, &here)) return here;
        return regionAddr(usa) + off;
    }
    // address + offset: still a GameAddr (any integer type, so it wins over the built-in u32 + int)
    template <class N, std::enable_if_t<std::is_integral_v<N>, int> = 0>
    constexpr GameAddr operator+(N n) const { return GameAddr(usa, off + u32(n)); }
};

// ---- Main loop and game state ----
inline constexpr GameAddr kGameObject{0x7FDE8000};        // the game object (+0x21B: the swap logo waits while set)
inline constexpr GameAddr kCurrentLevel{0x7FDE822C};      // the level loaded (scene number)
inline constexpr GameAddr kMainMode{0x7FDE8254};          // main loop mode: 1 hangar/next part, 2 mission select, 3 mission, 5 intro, 6/7 front end
inline constexpr GameAddr kMission{0x7FDE8258};           // the mission / next level number (mission select writes it)
inline constexpr GameAddr kMissionPart{0x7FDE825C};       // the next level's part
inline constexpr GameAddr kCurrentPart{0x7FDE8230};       // the part of the level loaded (FogSetLevel indexes the render table with it)
inline constexpr GameAddr kRenderTable{0x7FDBB57C};       // per level, 128 bytes: +4 far clip, fog records {type, RGBA, start, end} at +0x10 + part x 16 (environment.h)
inline constexpr GameAddr kMenuFrameSeconds{0x7FDE8288};  // the menu's frame time (seconds, float)
inline constexpr GameAddr kBootSplashTimer{0x7FDE85C8};   // the legal notice's countdown (float)
inline constexpr GameAddr kPreIntroTimer{0x7FDE8660};     // the black screen before the intro (float)
inline constexpr GameAddr kGameState{0x7FDE8668};         // 0 play, 1 loading / cutscene, 2 paused, 3 front end (setter GameStateSet 7FC03CD8)
inline constexpr GameAddr kGameFrameSeconds{0x80095D78};  // r13-0x5028: the game's frame time (float)

// ---- Level scripts ----
inline constexpr GameAddr kScriptFlags{0x7FDE8294};
inline constexpr GameAddr kScriptCounters{0x7FDE82A4};
inline constexpr GameAddr kScriptTimers{0x7FDE84A4};
inline constexpr GameAddr kTimerRunHi{0x80095D20}, kTimerRunLo{0x80095D24};    // script timer clock (running)
inline constexpr GameAddr kTimerDoneHi{0x80095D28}, kTimerDoneLo{0x80095D2C};  // script timer clock (done)

// ---- Level, objects, player ----
inline constexpr GameAddr kLevelTables{0x7FDECF10};       // the level's record tables
inline constexpr GameAddr kPlayer{0x7FDEFE14};            // the player struct (+0 craft)
inline constexpr GameAddr kStats{0x7FDF04F0};             // mission stats
// laser bolts (LaserBoltSetup 7FC6DF58, LaserBoltsUpdate? 7FC6EA40): 10 blocks of 32 records, 0x74 bytes each, block
// b at [kLaserBoltArray] + b * 0xF00; bit s of the word kLaserBoltMasks + 4 b = record s in use (bolt_end.cpp has the
// record's fields)
inline constexpr GameAddr kLaserBoltArray{0x80095E70};    // r13-0x4F30: the records (pointer)
inline constexpr GameAddr kLaserBoltMasks{0x7FDF1398};    // 10 words
inline constexpr GameAddr kWingmen{0x7FDF80B0};           // wingman manager: +0x14 the player's object, +0x18 / +0x1C wingmen's handles
inline constexpr GameAddr kObjectTable{0x7FDE9840};       // objects and handles (ObjectRegister 7FC0D53C): +0x274 object per index, +0x27C its u16 generation (the arrays follow each other: count = (+0x27C - +0x274) / 4), +0x280 8-byte handle slots, +0x284 u16 generation per slot
inline constexpr GameAddr kMissionUpgrades{0x80095E40};   // r13-0x4F60: upgrade bytes of this mission (7 bytes)
inline constexpr GameAddr kCameraPtr{0x80095DC8};         // r13-0x4FD8: the game camera
inline constexpr GameAddr kViewPtr{0x80095D80};           // r13-0x5020: the view being drawn (OBJsky::Draw reads it too): eye +0x24, rotation rows (world -> view) +0x74, near +0x124, far +0x128, fov +0x130
inline constexpr GameAddr kSwapCameraBlend{0x80099E90};   // r2-0x4B90: the camera blend time the swap logo passes
inline constexpr GameAddr kTerrainPatchTable{0x7FDF5A90};
inline constexpr GameAddr kHeightTerrainState{0x7FDF5E60};
inline constexpr GameAddr kMawShieldCoreVtable{0x7FDD1CD0};  // OBJmawShieldCore
inline constexpr GameAddr kAtatVtable{0x7FDD5824};        // OBJatat (obj +0x80)

// ---- Camera aspect constants (one copy per camera function) ----
inline constexpr GameAddr kCameraDefaultAspect{0x80096C64};  // CameraObjectInit? 7FC150B0 (+0x274)
inline constexpr GameAddr kHudCameraAspect{0x80099444};      // HudCameraInit? 7FCD3C38 (+0x58)
inline constexpr GameAddr kCameraAspect7FCD771C{0x800994F4}; // used by 7FCD771C
inline constexpr GameAddr kWorldCameraAspect{0x80099548};    // the world camera (PauseMenuDraw? 7FCDA190 area)

// ---- Front end / menus ----
inline constexpr GameAddr kMenuPtr{0x800962E8};           // r13-0x4AB8: the menu object (r3 of every Enter / Update)
inline constexpr GameAddr kCurrentMissionByte{0x800962EC};// r13-0x4AB4: the mission
inline constexpr GameAddr kLivesOrFrontEnd{0x800962EE};   // r13-0x4AB2: the overlay reads lives here; load_level writes 3 (front-end state)
inline constexpr GameAddr kScreenByte{0x800962EF};        // r13-0x4AB1: the screen shown (0x15 boot, 0x04 title)
inline constexpr GameAddr kCardPresent{0x800962F0};       // r13-0x4AB0: a memory card is there
inline constexpr GameAddr kLeaderYou{0x800962F2};         // r13-0x4AAE: "your" row on Rogue Leaders (-1 none)
inline constexpr GameAddr kScreenEnterTable{0x7FDE2E04};  // 38 x 12-byte pointer-to-member: each screen's Enter
inline constexpr GameAddr kScreenUpdateTable{0x7FDE3170}; // ... and Update
inline constexpr GameAddr kFrontEndTextKeys{0x7FDE22C8};  // the front end's text keys
inline constexpr GameAddr kLevelTextKeys{0x7FDE2A1C};     // 20 level name keys
inline constexpr GameAddr kMainMenuItemKey{0x7FDE3428};   // a text key the main menu uses (its item style)
inline constexpr GameAddr kTextTable{0x7FE1CB00};         // loaded text entries (0x94 each)
// The text table's entry count; the list of entry pointers is the next word. The USA header has one word more before
// it than the other releases (USA +0xC count / +0x10 list, the European and Japanese discs +0x8 / +0xC; TextLookup
// reads them there, measured 2026-12-13).
inline u32 textTableCount() { return u32(kTextTable) + (regionUsa() ? 0xCu : 0x8u); }
inline u32 textTableList() { return textTableCount() + 4; }
inline constexpr GameAddr kRankNames{0x800613A8}, kRankScores{0x800613EC};  // Rogue Leaders ranks
inline constexpr GameAddr kProgress{0x7FE1C4A0};          // options + save progress block (+0 changed byte, +0x654 cheats, +0x658 unlocks)
inline constexpr GameAddr kTextLayerA{0x80096200}, kTextLayerB{0x80096220};  // both set before the text layer pass can run? (unknown)

// ---- Pause menu ----
inline constexpr GameAddr kPauseItems{0x7FDCC7E0};        // 0x1C-byte item records
inline constexpr GameAddr kPauseMainPage{0x7FDCCB44};     // PAUSED, CONTINUE, ABORT (2), GAME / SOUND SETTINGS
inline constexpr GameAddr kPauseState{0x7FDF7E98};         // +0 paused, +1 pausing, +2 picture captured, +3 unpause asked, +4 unpausing (bytes), +8 t (float 0..1, PauseUpdate)
inline constexpr GameAddr kPauseT = kPauseState + 0x8;      // the pause's slowdown / fade amount (float): 0 running, 1 paused
inline constexpr GameAddr kHud{0x7FDF6310};                // the HUD (HudUpdate / HudDraw r3): +0 alpha (float)
inline constexpr GameAddr kHudFade = kHud + 0x4;            // the HUD's fade this frame (float, 1 shown): HudDraw multiplies +0 by it, then sets it back to 1; the pause writes 1 - t

// ---- Sound and music ----
inline constexpr GameAddr kMusicCueTable{0x7FDDBBC8};     // u16 song per track (track * 4)
inline constexpr GameAddr kCraftSoundGroups{0x7FDDB968};  // per craft: two u16 groups (A, B)
inline constexpr GameAddr kSoundMixer{0x7FE19510};        // also the loaded sound projects' slots (0x1C bytes each, room 64)
inline constexpr GameAddr kSoundSlotCount{0x7FE19C10};    // u8
inline constexpr GameAddr kSongTable{0x7FE19C14};         // loaded songs: u16 group, u16 song, data, flag (0 resident, 1 level); room 128
inline constexpr GameAddr kSongCount{0x80096260};         // u32 [r13 - 0x4B40]
inline constexpr GameAddr kSoundLevel{0x80096288};        // u16 [r13 - 0x4B18]: the level whose sounds are loaded, 0xFFFF none
inline constexpr GameAddr kMusicRequested{0x8009628B};    // u8 [r13 - 0x4B15]: set by MusicPlay, cleared by LevelSoundLoad
inline constexpr GameAddr kLevelSoundGroups{0x7FE1A214};  // u16 group list built by LevelSoundLoad (~34 entries)
inline constexpr GameAddr kVoiceManager{0x7FE1C1D8};      // two 0x70-byte voice / commentary slots
inline constexpr GameAddr kSoundTables{0x80096250}, kSoundFileName{0x80096254};
inline constexpr GameAddr kMem1HeapRecord{0x80068088};

// ---- Code addresses: functions compared or stored as values ----
inline constexpr GameAddr kCraftDestroyFn{0x7FC3E528};    // CraftDestroy, in every player craft's vtable

// ---- Return addresses (the lr a hook sees when called from that place) ----
inline constexpr GameAddr kRetScriptRunPart{0x7FC025A4};     // ScriptRun called for a level part's list
inline constexpr GameAddr kRetBootLoadingStep{0x7FC03BDC};   // GameFrameDelta from the boot loading loop
inline constexpr GameAddr kRetPauseBackToMain{0x7FCD9E6C};   // B on a page that is not Game / Sound / Abort
inline constexpr GameAddr kRetPauseClose{0x7FCDB010};        // PauseMenuClose
inline constexpr GameAddr kRetScreenUpdate{0x7FD6A700};      // __ptmf_scall from TitleMenuUpdate (a screen's Update)
inline constexpr GameAddr kRetScreenEnter{0x7FD6BC24};       // __ptmf_scall from TitleScreenChange (a screen's Enter)
inline constexpr GameAddr kRetDocDraw{0x7FD712A4};           // MovieEndDraw's call after the documentary's full-screen frame
inline constexpr GameAddr kRetDocUpdate{0x7FD71568};         // MovieUpdate's call in the documentary screen
inline constexpr GameAddr kRetTerrainSpanAlloc{0x7FD893E8};  // HeapAlloc from TerrainSetup (span array, Death Star)
inline constexpr GameAddr kRetHeightRowsCount{0x7FD8A308};   // TerrainRows from HeightTerrainSetup
inline constexpr GameAddr kRetHeightRowsAlloc{0x7FD8A3C8};   // HeapAlloc from HeightTerrainSetup (rows)
inline constexpr GameAddr kRetTileListAlloc{0x7FD8AA58};     // HeapAlloc from HeightTerrainLists (visible tiles)

}  // namespace rt::gaddr
