// Rebel Strike models and sounds from the player's own disc (thread "Rogue Squadron Recomp mod", 2026-12-09:
// "The user can supply the game iso, and we just backport the assets/code from Rebel Strike to a mod to use").
//
// "rs:<name>" works anywhere a model or sound file name is accepted (a weapon file's "Model", an effect's sound layer
// "File", world.model / Lua): <name> is a Rebel Strike model ("SFXSonicMine", "Xwing_wm": its _ge resource without the
// suffix) or a sound event ("player_jsf_sonic_mine_xplo"). The first time one is named, it is made from the disc chosen
// in the launcher (GAME > Game paths; read only through game_paths.h) into <user folder>\imported\rebel_strike\
// (models\<name>.glb, sounds\<name>.wav) and kept there until the disc image changes. Nothing read from the disc is
// ever shipped: the files exist on the player's PC only (pack_r2mod refuses imported files; mods only name "rs:...").
// With no disc set, an "rs:" name is simply missing (the game's own model, no sound).
//
// Formats: API\research\rebel-strike-import\FORMATS.md; a C++ port of tools\rebelstrike\rs_formats.py,
// rs_texpool.py, rs_export_models.py (models) and rs_sounds.py (sounds: audio/data's named events -> MusyX sfx ->
// macros / layers -> DSP-ADPCM samples, mixed to 16-bit stereo 32 kHz).
// Model axes as the disc has them (the same as weapon_models.h's: +Y up, +Z forward), 1 unit = 1 game unit;
// the most detailed LOD only; jointed parts placed by their _su nodes (rest pose).
#pragma once
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace rt::rsimport {

// every "rs:<name>" in text (as a JSON string: "\"rs:<name>\""), without the "rs:", added to out
void namesIn(const std::string& text, std::set<std::string>& out);

enum class Kind { None, Model, Sound, Texture };  // (Texture: "png@<texture>[#frame]", a PNG for the HUD: target_comp.cpp)
struct Made {
    Kind kind = Kind::None;
    std::filesystem::path path;  // the .glb / .wav / .png
    std::string why;             // when kind is None: why it could not be made
    bool cached = false;         // made before (nothing read from the disc this time)
};

// The conversion, no game state: name's file in cacheDir (made now, or found from before while the disc is the same).
// A sound event name wins over a model name. Can take seconds the first time (the model index: data.dat + bData.pool).
Made make(const std::string& name, const std::filesystem::path& cacheDir);
// Every model name on the disc (the index is built once, kept in cacheDir) / every sound event name
bool modelNames(const std::filesystem::path& cacheDir, std::vector<std::string>& out, std::string& why);
bool soundNames(std::vector<std::string>& out, std::string& why);
// An effect texture's frames as RGBA8 (w x h each, top row first), read from the disc now (no file is made): Rebel
// Strike's flipbooks ("smoke": the missile smoke's 20 frames, effects.cpp "Texture": "rs:smoke"). wantFrames: when the
// chunk's header says 1 frame, the count the game splits it into (RS's smoke manager 7F584EDC: 20); else at most this
// many (0: all). Seconds at worst (data.dat's directory); call it off the game thread.
bool textureFrames(const std::string& name, unsigned wantFrames, std::vector<std::vector<std::uint8_t>>& frames, unsigned& w,
                   unsigned& h, std::string& why);

// The .glb writer and PNG encoder (also rl_import.cpp's): a glTF's JSON text and its binary buffer -> .glb bytes; RGBA8
// rows (top row first) -> PNG bytes (false: the encoder failed)
void glbBytes(const std::string& gltfJson, std::vector<std::uint8_t> bin, std::vector<std::uint8_t>& glb);
bool pngBytes(const std::vector<std::uint8_t>& rgba, unsigned w, unsigned h, std::vector<std::uint8_t>& out);

#ifndef RS_IMPORT_STANDALONE
// <user folder>\imported\rebel_strike ("" without a user folder)
std::filesystem::path cacheDir();
// objects.cpp, each time the object files are read (game thread): makes the "rs:" names (names: without "rs:"; files
// made before are only looked up) and adds "rs:<name>" -> file to sounds / models, and every name import() made.
// Without a Rebel Strike disc: nothing (logged once a name).
void provide(const std::set<std::string>& names, std::map<std::string, std::filesystem::path>& sounds,
             std::map<std::string, std::filesystem::path>& models);
// Lua rs.import(name): make and register at once (weapon_models addExternal / custom_sound addFile)
Made import(const std::string& name);
#endif

}  // namespace rt::rsimport
