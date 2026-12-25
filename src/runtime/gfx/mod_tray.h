// The card tray of Lua mods (ui.tray, lua_play.cpp), drawn over the game: a wide box at the bottom centre with category
// tabs and a row of picture cards that are clicked or dragged into the world. The view and its actions: mod_ui.h.
#pragma once
#include <string>

struct ImDrawList;
struct ImFont;

namespace rt::gfx {
// Render thread, every ImGui frame (gfx/menu.cpp, between the toolbars and the mod window). visible false: the settings
// menu or the launcher covers the game: nothing is drawn and a drag ends. ui: the scale (1 at 1080p, times the F1
// "Editor GUI size"), t: seconds; body / title: the fonts (null: ImGui's own)
void drawModTray(ImDrawList* dl, float ui, float t, ImFont* body, ImFont* title, bool visible);
// Render thread: a card (card_icons.h) with its top-left at x, y and h tall: its symbol, or its own picture (a .png's
// path, "" none) in its colour on an empty card. dots: 1-12 dots along its foot (0 none). The tray's cards and the
// free camera's marks
void drawCard(ImDrawList* dl, float x, float y, float h, const std::string& icon, const std::string& image, unsigned color,
              const std::string& caption, bool lit, int dots = 0);
}  // namespace rt::gfx
