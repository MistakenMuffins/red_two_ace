// The keyboard for the front-end menus (lua_menu.cpp): while the Passcodes screen shows, typing
// on the keyboard enters the code, and the keyboard's game bindings (W A S D, Space, Shift...)
// are held back so the letter grid does not move as well.
#pragma once

namespace rt::lua::menu {
// Registers the input layer that does it, once Aurora's input runs (input.cpp init).
void registerKeyboardLayer();
}  // namespace rt::lua::menu
