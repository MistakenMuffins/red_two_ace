// The settings menu's row widgets for rows added by tools (ext.h settingsRows): the same look, selection and
// controller navigation as the menu's own rows. Call them only from a settingsRows handler (render thread, inside
// the menu's page).
#pragma once

namespace rt::gfx::rows {
void heading(const char* text);
// each true when the player changed it / pressed it this frame
bool toggle(const char* text, bool& value, const char* help);
bool list(const char* text, int& cur, int count, const char* const* names, const char* help);
bool button(const char* text, const char* caption, const char* help);
// a button that asks for a second press: armed keeps that state between frames (the caller's own bool)
bool confirm(const char* text, const char* caption, const char* again, bool& armed, const char* help);
// Launcher: starts the game with the settings, as its Start game row does (or opens the disc page when no disc is
// chosen yet); false then
bool startGame();
}  // namespace rt::gfx::rows
