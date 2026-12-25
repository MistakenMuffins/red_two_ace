// Hi-detail ships in cutscenes (2026-12-16; research: API\research\cutscene-hi-detail_working_feature\CLOSE-UPS.md).
//
// Why: the game's own scenes draw ships with their hangar models (plCraft/<craft>_ha, 2-5x the data of the flight
// models: SceneLoadCraftModels 7FD54AB0 + vt+0x4C SetAltModel), so their close-ups look detailed. Ours filmed the
// flight models, which look like small toys up close.
//
// How: every model instance the game makes is noted with its name (hle_ModelCreate, world_spawn.cpp). A name that is
// one of the crafts with a hangar model (xwing, ywing, awing, bwing, tie, vader, falcon, slave, snowspeeder, shuttle,
// nsf) gets that hangar pack loaded (level_assets requestDataPack, as menu_ship.cpp does, under the prefix "r2hd_")
// and each ship of that craft gets its own instance of it (an instance keeps per-draw state: one shared instance culled
// every ship and crashed). While hi-detail is on, ModelDraw 7FC11DDC draws the ship's hangar instance in place of its
// flight one, at the same world matrix (terrain.cpp hle hook), and the ship's ModelInstDraw 7FC134DC (glows +
// self-shadow of the flight model) is skipped. The object itself, its AI, paths, guns and update never change: only
// what is drawn. Our instances are freed when their ship's instance goes and before LevelUnload.
//
// When: mode "scenes" (default): while a cutscene plays (cutscene::playing) or a second view draws (ext::secondView:
// the editor's mini cam, scrub, preview, render); mode "always": all the time (the test mod's key); "off". Packs load
// in custom levels only (mode "always": any level), when a ship of that craft is first made, so they are ready before
// a scene starts. They go with the level (LevelUnload drops data packs) and are asked for again.
//
// Crew (cutscene.set_hi_detail_crew, the hi_poly_ships mod): on top of the mode, your craft ([kPlayer]) and your
// wingmen (wingext::all) draw their hangar models all the time, in live play and in any level; only the crafts they
// fly are loaded for it. Their wings open (the flight instance's animation channel 1): the flight model, as below.
//
// Pilot (research: API\research\cutscene-pilot\CUTSCENE-PILOT.md): the hangar models have no pilot (the flight
// models have one built in). The game's scenes seat a separate PilotPlayer model (plCraft/pilot_ha) on a node of the
// hangar model (OBJcutsceneCraft::SetAltModel 7FD68398, table 0x80060B14); we do the same, after the ship's hangar
// draw, for the ships the shown scene names (cutscene::scenePilots: the scene graph's PILOT IN COCKPIT), the crew,
// or every seated ship (cutscene.set_hi_detail_pilots(true)). Seats: X/Y/A/B-wing, Falcon, snowspeeder (2, only with
// a non-"calamari" hangar model).
//
// Fit: per craft scale and offset (model space) for a hangar model whose size or centre differs from the flight model's.
//
// Lua (cutscene.*): set_hi_detail("scenes" | "always" | "off"), get_hi_detail(), set_hi_detail_crew(on [, wingmen]),
// get_hi_detail_crew(), set_hi_detail_pilots(all), get_hi_detail_pilots(), set_hi_detail_fit(craft, scale, x, y, z),
// set_hi_detail_map(model name, craft | false), get_hi_detail_info(). LUA-API.md "Hi-detail ships".
// Game thread only.
#pragma once
#include "ctx.h"

#include <string>

namespace sol {
class state;
}

namespace rt::hidetail {

// hle_ModelCreate: the game made instance `handle` of model `name`
void noteModel(u32 handle, const std::string& name);
// once a game frame (hle_GameFrameDelta): loads packs, makes each ship's own hangar instance, poses them
void frame(Ctx& c);
// hle_LevelUnload, before the game's: frees our hangar instances while their level still stands
void levelUnloading(Ctx& c);

// Around ModelDraw (its arguments: handle r3, matrix r5): begin swaps the handle (and the matrix, for a fit) in c; end
// puts the stack back. Call end after the original whatever begin did. skipInstDraw: ModelInstDraw (handle r3) must
// not run (the ship's ModelDraw drew its hangar model this time).
struct Swap {
    bool on = false;                     // drawing the hangar instance
    u32 sp = 0;                          // the stack pointer to put back (a fitted matrix sits below it), 0 none
    const std::string* craft = nullptr;  // (the first draw's log line)
    u32 ship = 0;                        // its pilots are drawn in endDraw (0: none) ...
    u32 mode = 0, mtx = 0, flags6 = 0;   // ... with the ship's ModelDraw arguments (r4, r5 as drawn, r6, f1)
    double alpha = 0;
};
Swap beginDraw(Ctx& c);
void endDraw(Ctx& c, const Swap& s);
bool skipInstDraw(u32 handle);
// A winged craft's wings (2026-12-18: B-wing WINGS DOWN in a cutscene moved its engine glows but the ship stayed
// folded): the hangar models have no wing animation (they stand folded), so a ship whose wings are not folded
// (open > 0.001, +0x1EC) is drawn with its own flight model, which shows them. Told each frame by the winged puppets'
// cutscene update (hle_game.cpp puppetWings) for the ship's model instance handles
void noteWings(u32 handle, float open);

// The ship with this model handle (object +0xC8) is a craft with a pilot seat (the scene graph's PILOT IN COCKPIT)
bool seated(u32 handle);

void bind(sol::state& lua);  // cutscene.set_hi_detail & co. (lua_core.cpp)
void reset();                // Ctrl+R: Lua's maps and fits go, mode back to "scenes", crew and all pilots off

}  // namespace rt::hidetail
