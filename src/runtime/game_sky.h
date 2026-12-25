// The game's own skies in any level (game_sky.cpp): "hoth", "endor_1", ... in the sky list (sky.h), drawn by the
// game's own sky code from the player's disc. Nothing of the game is shipped but a small picture of each for the
// editor's list (leveleditor\skyboxes\<name>.png, preview()).
//
// How: a sky is OBJsky, made by SkyCreate 7FD8C8FC at level setup for the mission in 0x7FDE822C (and its part,
// 0x7FDE8230): its dome model "sky%02d" and the mission's layers (OBJsky::Init 7FD8BED4). For another level's sky the
// models of that level's sky (every model folder of the level's resources whose name has "sky", from the disc index)
// come in as a donor pack (level_assets.h), then SkyCreate runs with the mission and part set to that level's for the
// call: the game builds that sky exactly as in its own level. Its Update (hooked) and Draw run with them set again,
// so layers turn and drift as there. The level's own sky object stays; while another level's sky is chosen, the
// level's own draw call draws ours instead (and the object list's draw of ours draws nothing).
// Chosen as any sky: level.json "sky", sky.set, the editor's SKYBOX page. The level's own mission and part: its own sky.
//
// Threads: the game's thread.
#pragma once
#include "ctx.h"

#include <string>

namespace rt::gamesky {

void registerAll();       // adds the game's skies to the sky list (custom_level.cpp, at Lua start)
void frame(Ctx& c);       // makes / removes the chosen sky's object (lua_update.cpp, once a frame)
bool owns(u32 obj);       // our sky object (hle_SkyDraw: the object list's own draw of it is skipped)
// LevelUnload, before the game deletes the level's objects: removes our sky object under its own level and part, as
// frame() does (OBJsky::Remove frees its layers by the mission and part in 0x7FDE822C / 0x7FDE8230: under the custom
// level's numbers it freed the wrong ones, the heap broke and the next level ran out of memory)
void levelUnloading(Ctx& c);
void levelUnloaded();     // (LevelUnload: its object went with the level)
// The fog colour the game uses with that sky (its level's fog record, render table 0x7FDBB57C). false: not one of these.
bool fogColour(const std::string& name, u8& r, u8& g, u8& b);
// A game sky's picture: leveleditor\skyboxes\<name>.png (a small panorama, not the sky itself), "" when none.
std::string preview(const std::string& name);

}  // namespace rt::gamesky
