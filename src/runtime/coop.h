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
bool watchSelect(Ctx& c);            // before SELECT MISSION's update: true, this game only watches the host's (its pad is taken)
void quitClicked();                  // QUIT GAME on the watching screen, by mouse (any thread)
bool followsHost();                  // this player joined and has a pilot: on to where the host chooses the mission
void hangarPilotDrawn(Ctx& c, u32 pilot, u32 pass);  // the hangar's pilot was drawn (its draw's two passes): the partner's too
void levelUnloading(Ctx& c);         // before the game deletes a level's objects (hle_LevelUnload)
bool holdLaunch(Ctx& c);             // the hangar's update (r3): true, it waits for the partner's craft (hle_HangarUpdate)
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
    std::string head, text;  // a message, and a smaller line under it ("" none): in the menus at the top
    bool middle = false;     // in the middle of the screen
    bool waits = false;      // it waits for the partner (shown moving)
    bool watching = false;    // the host's SELECT MISSION is watched: an outline, a bar at the top with QUIT GAME
    bool quitSure = false;    // which was pressed once
    bool shipSelect = false;  // this player has a craft in ship select, and the screen is dark until the partner has
    enum TheirShip { OnTheWay, Choosing, Ready } theirShip = OnTheWay;
    std::string name;       // the partner's
    bool together = false;  // both fly the same mission
    int lives = 0;          // the partner's
    bool placed = false;    // their craft is about, on the screen at (-1..1, from the middle, up):
    bool behind = false;    // (or behind the camera)
    float x = 0, y = 0, away = 0;
    float topX = 0, topY = 0;  // a point a little above their craft, there too
    float health = 1;          // 0..1 of their craft's full health
};
Overlay overlay();
std::string partnerName();
}  // namespace rt::coop
