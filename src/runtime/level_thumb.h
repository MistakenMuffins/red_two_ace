// A custom level's thumbnail (Lua level.thumbnail(), level_thumb.cpp): a picture of the game's next frame as the
// game drew it, cropped to 16:9 and shrunk to 640 x 360, written as a PNG (the level's thumbnail.png). None of Red
// Two's GUI is on it: the menus, mod windows and toolbars, HUD panels and the free camera's lines are drawn after
// the game's picture.
//
// Threads: request and poll on the guest thread (Lua; custom_level.cpp luaFrame), displayCopy where gfx/gx_bridge.cpp
// meets the game's display copies.
#pragma once
#include <string>
#include <vector>

namespace rt::thumb {

// Asks for the next frame, written to pngPath (UTF-8; replaced if it is there). "" asked, else why not (one at a time).
// owner: who collects it with poll ("level": level.thumbnail; "ui": ui.snapshot). width x height: the PNG's size; the
// middle of the frame at that shape is shrunk to it (default 640 x 360, 16:9).
std::string request(const std::string& pngPath, const std::string& owner = "level", unsigned width = 640, unsigned height = 360);
bool busy();
// The same picture kept in memory instead of written (the level editor's RECORD PREVIEW: mission_previews.cpp): poll
// hands it out in Result rgba (width x height, RGBA). "" asked, else why not.
std::string requestPixels(const std::string& owner, unsigned width, unsigned height);

// gfx/gx_bridge.cpp, right before a display copy that lands in the frame buffer the VI shows (the EFB still holds
// that part of the picture): the copy's EFB rectangle (logical units, the 640 x 480 frame buffer), where it lands in
// the XFB (line, of lines), and whether it completes the frame.
void displayCopy(unsigned srcX, unsigned srcY, unsigned width, unsigned height, unsigned line, unsigned lines, bool completes);

struct Result {
    bool ok = false;
    std::string path;  // the PNG (UTF-8)
    std::string why;   // not ok: why not
    std::vector<unsigned char> rgba;  // requestPixels: the picture
    unsigned width = 0, height = 0;
};
// Guest thread, once a game frame: collects the picture once the GPU has it and writes the PNG. true once per
// request of that owner, with how it went (another owner's request moves on, but is not handed out here).
bool poll(Result& out, const std::string& owner = "level");

}  // namespace rt::thumb
