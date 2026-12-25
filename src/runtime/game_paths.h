// Other games' files on the player's PC (thread "Link a Rebel Strike disc path for mods", 2026-12-09).
//
// The player picks each one once in the launcher (GAME > Game paths); every system and mod that uses that game's
// assets reads them from there, never from a path of its own:
//   rebel_strike  Star Wars: Rogue Squadron III - Rebel Strike, the player's own GameCube disc image (USA, GLRE64:
//                 .iso, .gcm, .rvz or .wia), settings.ini rs_disc_path
//   rs1           Rogue Squadron 3D (PC, 1998), the player's own install folder (DATA.HDR / DATA.DAT under it, its
//                 ROGUE\ or ROGUE\DATA\OUT\), settings.ini rs1_folder
// Nothing from either game ever ships with Red Two or in a mod (.r2mod): what is made from them is made on the
// player's PC (<user folder>\imported\<game>\) and stays there.
//
// Mods say which they need in mod.json: "needs": ["rebel_strike"] (or "rs1"). A mod whose game is not set is not
// loaded and the MODS page says what it needs (lua_core.cpp, mod_list.h). Lua: games.* (lua_player.cpp).
//
// Threads: everything is behind one mutex (the menu's thread and the game's both call in).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace rt::gamepaths {

enum class Game { RebelStrike, Rs1, Count };

const char* id(Game g);     // "rebel_strike", "rs1" (mod.json "needs", Lua)
const char* title(Game g);  // "Rebel Strike", "Rogue Squadron 3D"
bool fromId(const std::string& id, Game& g);  // also "rs" / "rogue_squadron_3d" / "rs3d"

// The path chosen in the launcher ("" = none). Read from settings.ini at first use.
std::string path(Game g);
// Why path cannot be used for g ("" = it can); what: what it is ("Rebel Strike (GLRE64), RVZ image, 1.12 GiB").
std::string check(Game g, const std::string& path, std::string* what = nullptr);
// The chosen path is set and usable (checked once per path, again after set()).
bool available(Game g, std::string* why = nullptr, std::string* what = nullptr);
// Chooses (or with "" clears) g's path: false + why when it is not g's. Saved to settings.ini at once.
bool set(Game g, const std::string& path, std::string& why);

// The folder rs1's DATA.HDR / DATA.DAT are in ("" + why when none)
std::string rs1DataDir(std::string& why);

// Rebel Strike disc files (the disc's own file names, "/" separated, e.g. "Rogue3/data.dat"). The image is opened
// once and kept open until the path changes.
bool rsFiles(std::vector<std::string>& names, std::string& why);
bool rsFileSize(const std::string& name, uint64_t& size);
bool rsRead(const std::string& name, std::vector<uint8_t>& out, std::string& why);
// a part of one (big files: data.dat is hundreds of MB)
bool rsReadPart(const std::string& name, uint64_t off, uint32_t len, void* dst, std::string& why);

}  // namespace rt::gamepaths
