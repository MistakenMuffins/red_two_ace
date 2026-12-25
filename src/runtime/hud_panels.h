// The mods' HUD panels (hud.panel, lua_hud.cpp) and the rule every mod GUI follows: it shows only while the
// player's HUD does. Seen from the renderer and the rest of the runtime without sol2.
//
// Hidden, always: not flying in a mission (paused, loading, front end), the player's craft dying, dead, out of
// bounds (turned back) or flying back in after a respawn (craft state +0x370 1, 2, 6, 8).
// Hidden unless the GUI has its cutscene flag: a movie cutscene (the scene player's flag, wingman manager +0x10,
// set by WingmenSetCutscene? 7FCE9248 from the scene code; craft state 3, 4, 5 docking or 7 cutscene), or a custom
// cutscene (cutscene.h, also in a custom level's edit mode).
// Faded: with the mod pause's HUD fade (game.set_pause), as the game's own HUD.
#pragma once

struct ImDrawList;

namespace rt::hudui {
// render thread (gfx/menu.cpp, after the wingman lock icon), inside an ImGui frame: the panels
void draw(ImDrawList* dl, float ui);
// render thread, menuImGuiInit (gfx/menu.cpp, before the font atlas is built): every mod folder's fonts\*.ttf / *.otf,
// for hud.panel's font option. Fonts are read once, when the game starts (ImGui 1.91 builds its atlas once)
void loadModFonts();
// Any thread: a mod GUI may show now (cutsceneOk: it has the cutscene flag, so a movie cutscene doesn't hide it)
bool shown(bool cutsceneOk = false);
// Any thread: the HUD's fade now, 0 .. 1 (the mod pause fades the HUD; 1 in a cutscene a GUI shows in)
float fade();
// Any thread: a movie cutscene plays now
bool cutscene();
// Any thread: a mod window (ui.window) may show now. Looser than shown(): only the game's pause menu, the
// player's craft dying, dead, out of bounds or respawning, and movie cutscenes (unless cutsceneOk) hide it (a
// window stays up while a swapped craft loads or the mod pause fades the HUD)
bool windowShown(bool cutsceneOk = false);
// Any thread: hud.set_radar(false) hides the game's radar (play_mode.cpp's HudDraw hook sets RadarDraw?'s own
// skip byte around the draw)
bool radarHidden();
// Any thread: hud.set_cockpit_only(true): the game's HUD (radar, health, secondary, ...) only in the cockpit view; the
// outside views draw none of it (Rogue Elites, 2026-12-06)
bool cockpitOnly();
// Any thread: the clean view (recording, 2026-12-17; ui.set_clean_view, the Developer-mode Clean view hotkey): every
// overlay hidden while the settings menu is shut: the game's HUD (play_mode.cpp HudDraw), every ImGui window and
// overlay (gfx/menu.cpp cleanViewFrame: editor, tools, toasts, mod GUIs) and the mouse pointer (input.cpp). Cutscene
// letterboxes stay. Only the drawing: shown() / windowShown() are unchanged (they also gate play: secondary fire, mod
// windows staying open), and an open mod window still takes its keys
bool cleanView();
void setCleanView(bool on);
}  // namespace rt::hudui
