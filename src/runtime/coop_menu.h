// Online co-op in the game's own menus (coop_menu.cpp): MULTIPLAYER on the title screen.
#pragma once

namespace rt::coopmenu {
bool shown();                  // one of its screens is up
bool typing();                 // the player writes a code or a name: the keyboard's keys are letters
void key(const void* event);   // an SDL key press
bool keysHeld();               // while typing: the game must not take them for buttons
void afterLoad();              // a state was loaded
void open(int titleRow);       // MULTIPLAYER on a main menu of another's (the Lua one): its first page is the next OPTIONS
                               // setup, and its BACK comes back to that menu's row titleRow
bool opening();                // the next OPTIONS setup is one of its pages
}  // namespace rt::coopmenu
