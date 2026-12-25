// The sky, swappable (sky.cpp). Custom levels pick their sky by name in level.json ("sky"), and Lua
// can change it with sky.set(name). The game's own levels keep the game's own sky unless a mod asks.
//
// How it hooks the game: OBJsky::Draw (SkyDraw, 0x7FCEC230, the OBJsky vtable 0x7FDCDF70 +0x14, object
// r3, pass r4) is the hle hook (hooks.txt). Each call goes through draw() below:
//   "default"   the game's own sky (OBJsky::Draw as it is)
//   "none"      nothing drawn: an empty background (what is behind the sky is the clear colour)
//   <name>      a sky someone added with add(): its draw function runs instead of the game's
//               (returning false falls back to the game's own sky for that call)
//
// For the skybox thread (2026-11-30): register each exported skybox once at start (or when its files
// are found) with sky::add("hoth", "Battle of Hoth", fn). A name asked for before it is added is kept
// as wanted: the game's sky shows until a sky of that name is added, then it switches by itself.
// NOTE: 0x7FCEC230 is OBJsky::Draw from the vtable (static analysis); that it is the whole sky dome is
// a guess until sky.set("none") is seen to take the sky away. The first call per level is logged.
//
// Threads: the game's thread (the hook, Lua). The list is guarded by a mutex for anything else.
#pragma once
#include "ctx.h"

#include <functional>
#include <string>
#include <vector>

namespace rt::sky {

// draws a sky in place of the game's: object r3 and pass r4 are as the game passed them to
// OBJsky::Draw. Return true when drawn (the game's sky is skipped), false to draw the game's.
using DrawFn = std::function<bool(Ctx& c, u32 skyObject, u32 pass)>;

struct Info {
    std::string name;   // what level.json and sky.set use: "hoth", "none", "default"
    std::string label;  // shown in menus: "Battle of Hoth"
    std::string source; // where it came from: "game", "skyboxes\\hoth" (free text)
};

// Adds (or replaces) a sky. name: letters, digits, _ and - only ("default" and "none" are taken).
bool add(const std::string& name, const std::string& label, DrawFn fn, const std::string& source = {});
bool remove(const std::string& name);
// Picks the sky: "default", "none" or an added name. A name not added yet is kept as wanted (false
// is returned and the game's sky shows until it is added). "" = "default".
bool select(const std::string& name, const char* who = "lua");
std::string selected();  // the name asked for (may be wanted, not added yet)
std::string shown();     // what is drawn now: "default", "none" or an added name
std::vector<Info> list();  // default, none, then the added skies by name
bool exists(const std::string& name);

// hle_SkyDraw (hle_game.cpp): one OBJsky::Draw call
void draw(Ctx& c);
// The level changed (custom_level.cpp, once a frame): a new level goes back to "default" unless a
// custom level picked its own sky (it calls select itself after this).
void levelChanged(int level);

// Sky tint: every sky drawn (the game's own and a swapped one) is mixed toward a colour by amount (0 = as it is,
// 1 = all that colour), so a sky can match the fog (environment.cpp drives it in custom levels; night fog on a day sky).
// How: draw() brackets the sky with the bridge's tint markers (gx_bridge.h kSkyTintMagic), which draw it with GX fog
// at a constant factor. setTint(.., 0) turns it off.
void setTint(u8 r, u8 g, u8 b, float amount);
// Horizon blend (swapped skyboxes only): a band of a colour over the cube's lower part, solid up to the horizon and
// fading out topDegrees above it (gx_bridge.cpp skyHorizonBand), so the fogged ground melts into the sky. amount 0 = off.
void setHorizon(u8 r, u8 g, u8 b, float amount, float topDegrees);
void horizon(u32& rgb, float& amount, float& topRadians);  // (skybox_files.cpp, for each cube)

}  // namespace rt::sky
