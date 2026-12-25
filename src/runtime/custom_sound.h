// Custom sound files (thread "Add custom weapons", 2026-12-07: "ensure a custom sound is able to be loaded too").
// WAV files in objects\sounds\ next to red_two.exe, a mod's objects\sounds\ and the custom level's objects\sounds\
// (a later layer's file of the same name wins), played by name (the file name without .wav): an effect file's
// "sound" layer with "File", or Lua through world.effect. Loaded on first use (SDL_LoadWAV, any WAV SDL reads:
// PCM 8/16/24/32-bit, float, mono or stereo, any rate), converted to 16-bit stereo, and mixed into the game's own
// output blocks (audio.cpp push), so the master volume, the WAV dump and every speaker setup carry them.
// Placed at a point: quieter with distance from the camera (silent at Range) and panned left / right.
// All of them follow the game's sound effects volume (Options > Sound Settings), read live at every mix.
#pragma once
#include "ctx.h"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace rt::csound {
// The sound files in use (objects.cpp, every time the object files are read): name -> path
void setFiles(const std::map<std::string, std::filesystem::path>& files);
bool exists(const std::string& name);
// one more file (rs_import.cpp: an "rs:<name>" sound made from the Rebel Strike disc); the next setFiles replaces it
void addFile(const std::string& name, const std::filesystem::path& path);
// Game thread: plays sound file `name` (volume 0-4; pos: a world point, null = no place, full volume both sides;
// range: silent past this distance from the camera). False when there is no such file or it does not load.
bool play(const std::string& name, double volume = 1.0, const double* pos = nullptr, double range = 3000.0);
// audio.cpp push (game thread): the playing sounds' next `frames` frames at `rate` as 16-bit stereo into `out`
// (frames x 2); false (out untouched) when nothing plays
bool mix(std::vector<s16>& out, u32 frames, u32 rate);
// The sonic mine's silence (hardpoints.cpp, RS-WEAPONS.md): the game's own music and sounds fade to `level` (0-1) over
// `down` s, stay there `hold` s and come back over `up` s; a new duck starts from where the last one is now. The custom
// sound files are not ducked. Any thread.
void duck(double down, double hold, double up, double level);
// audio.cpp push: the game's own sound's gain now (1 = no duck)
float duckGain();
}  // namespace rt::csound
