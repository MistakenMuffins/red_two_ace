// Screenshots (screenshot.cpp): the game's picture as a PNG in <user folder>\screenshots\, through the same capture as a
// custom level's thumbnail (level_thumb.h). Red Two's own GUI (its menus, mod windows, the editor's panels) is drawn
// after the game's picture, so none of it is on the PNG.
//   - The Screenshot hotkey (settings HkScreenshot, Print Screen by default).
//   - Automated runs: R2_SCREENSHOT=<seconds>[,<seconds>...] takes one at each of those times after the start (e.g.
//     R2_SCREENSHOT=30,45 with R2_BACKGROUND and an R2_INPUT script: pictures of the menus without driving the window).
//     A name instead of seconds (R2_SCREENSHOT=main,mission_select) takes one once that screen (nav.h currentScreen)
//     has been up 1.5 s; R2_INPUT_UNTIL=<screen> stops the R2_INPUT script there (input.cpp).
#pragma once

namespace rt::screenshot {

void take();  // the next frame, written to a new file (the hotkey)
void tick();  // once per vblank (guest thread): the timed pictures, and the file once the GPU has the picture

}  // namespace rt::screenshot
