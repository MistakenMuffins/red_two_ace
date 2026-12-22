// Online co-op (coop.cpp): what the rest of the port asks and tells it. On the game's thread, but for overlay() and
// partnerName(), which the menu's drawing calls there too.
#pragma once
#include <string>

#include "ctx.h"

namespace rt::coop {
void frame(Ctx& c, bool cinematic);  // each frame of the game's (hle_GameFrameDelta)
bool isPartner(u32 craft);           // the partner's craft: no other code may destroy it, count it, ...
bool session();                      // a game is open or joined: no save states
bool replaying();                    // the shot being fired is the partner's

void playerCreated(Ctx& c);          // the game made the player's craft
void missionStart();                 // as the game starts a mission (hle_MissionStart)
bool lifeLost();                     // the last ship is lost: true if the partner gave one of theirs
bool skipWanted(u32 scene);          // the partner skipped this scene
void skipped(u32 scene);
void boltFired(Ctx& c);
void torpedoFired(Ctx& c);
bool areaTriggers(Ctx& c, void (*original)(Ctx&));  // true: done for both players

void open(bool host, const std::string& code);  // host a game or join one, with the player's settings (coop_menu.cpp)
void note(const std::string& text);  // a few seconds on the screen
struct Overlay {
    std::string center;     // in the middle of the screen
    std::string line;       // in the menus, small
    std::string name;       // the partner's
    bool together = false;  // both fly the same mission
    int lives = 0;          // the partner's
    bool placed = false;    // their craft is about, on the screen at (-1..1, from the middle, up):
    bool behind = false;    // (or behind the camera)
    float x = 0, y = 0, away = 0;
};
Overlay overlay();
std::string partnerName();
}  // namespace rt::coop
