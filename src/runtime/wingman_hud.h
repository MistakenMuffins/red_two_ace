// The wingman command HUD (wingman_cmd.cpp), seen from the rest of the runtime without sol2: the
// torpedo-style lock icon and the command prompt a mod shows with hud.lock / hud.prompt, and the
// d-pad the prompt takes from the game while it is open.
#pragma once

struct ImDrawList;
struct PADStatus;

namespace rt::wingcmd {
// render thread (gfx/menu.cpp, after mouse::draw): the lock icon and the prompt, over the game
void draw(ImDrawList* dl, float ui);
// input poll (input.cpp, after the scripted presses, before the game's state is made): while a prompt
// is open its d-pad presses go to the prompt and never reach the game (and a direction still held
// when it closes stays the prompt's until let go)
void filterPad(PADStatus& port1);
}  // namespace rt::wingcmd
