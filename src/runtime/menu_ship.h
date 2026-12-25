// A live 3D ship in the front-end menus (menu_ship.cpp), for Lua's menu.ship (LUA-API.md "A 3D ship in the menus").
//
// What the menus show now (2026-12-04: "the menu uses static images of the ships closing its wings")
//   The X-wing / B-wing in the menus are flat cut-out pictures: the front-end models xwingFrontLeft / BackLeft /
//   FrontRight / BackRight (and bwing*) in data.dat "frontend", each a card with a wing picture, moved by its own
//   _an. This adds a real ship model in their place, its S-foils moved by the ship's own animation.
//
// How (main.dol, 2026-12-04)
//   Model: the hangar ship of Rogue2/data.dat ("plCraft/<craft>_ha": model <Craft>_hangar, its _an animation, a
//     texture pool), loaded whole as a pack under names of its own (level_assets.h requestDataPack, prefix "r2ms_").
//   Object: a plain front-end object (OBJfrontend, vtable 0x7FDE63F4: Update does nothing, Draw 7FD798F8 draws the
//     model at +0xC8 with the matrix at +0x84 while +0xE1 != -1), made like OBJfrontendPanelCreate? 7FD799B8 makes
//     the menu's own (ObjectNew 0xEC with object group [r13-0x5018] = 0xF, ObjectRegister?) and set up like
//     OBJfrontend::Init 7FD797C4, with our model name. The front end deletes it with its own objects when it ends.
//   S-foils: as the hangar craft (7FD5FE60..) and the player's X-wing (7FC3014C, SFoilsAnimate 7FC64BAC):
//     AnimFind?(model name) -> AnimPlayerSetAnim, then each frame AnimPlayerSetTime(0..1) + AnimPlayerApply and
//     ObjectAddModel? (the pose update).
//   Place: in the menu camera's own space (camera at 0 looking down -z, as the front end's own pieces: the X-wing
//     cards stand at (0, 0, -110..-190)), at (x, y, -distance).
#pragma once
#include "ctx.h"

namespace rt::menuship {
// The title menu's frame (lua_menu.cpp, each front-end screen's Update): loads, makes, places and animates the ship.
void frame(Ctx& c);
}  // namespace rt::menuship

#include "lua_core.h"
namespace rt::lua::menuship {
// menu.ship / menu.ship_foils / menu.ship_info (after menu::bind)
void bind(sol::state& lua);
// a reload: the ship goes until a mod asks again
void reset();
}  // namespace rt::lua::menuship
