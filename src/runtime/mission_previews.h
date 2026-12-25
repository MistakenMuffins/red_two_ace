// Custom missions' own pictures on the mission select's hologram panels (endless grid step 5, 2026-12-12).
//
// How the game shows a preview (API\research\mission-previews\MISSION-PREVIEWS.md)
//   One 640 x 480 video (rogue2/lvlvideo.movie) holds all sixteen missions as a 4 x 4 mosaic of 160 x 120 tiles. Each
//   of the six panels (OBJProjection, Draw 7FD853A8) binds the current frame's Y / U / V planes (I8 textures, 4:2:0;
//   MovieBindFrame? 7FD839D4 makes GX texture objects from the movie player's plane pointers) and a texture matrix
//   shows only its own tile: slot = the grid cell's +6, column slot % 4, row 3 - slot / 4 counted from the top of the
//   planes. All sixteen tiles are taken.
//
// What we add
//   A custom level's grid cell gets picture slot 16 + n (n: its picture here) when its folder has preview.movie or
//   thumbnail.png. Around the draw of a panel showing such a slot, the movie player's three plane pointers point at
//   our own 640 x 480 mosaic in the heap extension (runtime.h kPreviewTex) and the panel's slot at a tile of it that
//   holds the picture, so the game draws it as one of its own (static noise, tint, the hologram look). Each panel
//   has its own tile; a tile is written again only when its picture or video frame changes (the GPU side hashes
//   texture memory, so a changed tile shows by itself). A level with neither file keeps its host's tile.
//
// The files (in the level's folder, beside level.json)
//   preview.movie: the game's own movie format (Factor 5; header 0x40 bytes, then per frame a 0x20-byte record and a
//     baseline JPEG whose scan data is NOT byte-stuffed). Any size: each frame's middle 4:3 is shrunk to 160 x 120.
//     Loops at its own fps.
//   thumbnail.png: a still (16:9, 640 x 360): its middle 4:3, shrunk.
//
// Threads: the game's thread (mission_grid.cpp and the draw hook).
#pragma once
#include <string>

namespace rt {
struct Ctx;
}

namespace rt::previews {
// The mission select opens: forget the pictures and tiles of the last time
void reset();
// The grid picture slot for a custom level's own picture (16 and up), or -1 when its folder has neither file.
// thumbnailPng: the level's thumbnail.png path (preview.movie is looked for beside it); fallback: the slot drawn if
// the file turns out unreadable (its host's tile).
int slotFor(const std::string& levelId, const std::string& thumbnailPng, int fallback);
}  // namespace rt::previews
