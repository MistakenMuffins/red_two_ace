// Object tracking, the mission script's parts and the kill queue (object_track.cpp), on the guest thread.
//
// Tracked objects: every object the game counts as it appears (StatsObjectAdded), world.spawn's, the player's craft,
// the crafts the game arms (WeaponInit) and the ones CraftDestroy is given. The game's own object list has not been
// found: this is the list picking, wingman orders, target lists and Lua's object queries use.
//
// The mission script (ScriptRun): each trigger list's runs are counted; a level's parts are its setup lists, numbered
// by first sight per level (Lua mission.get_part, the mission_part event). The cheats' NEXT CUTSCENE / NEXT OBJECTIVE
// / WIN force the waiting trigger that moves the mission on (a trigger loses its conditions: it fires at its list's
// next run), or destroy the object whose own death script does.
//
// Names: debug\events.txt (mods::debugDir; optional) names a level's parts and flags, one per line:
//   seq l02 part 1 = First TIEs        seq l02 part 1 cutscene 1 = Second batch        seq l03 flag 2A = AT-ATs
//
// The hooks here (hooks.txt): ScriptRun, the sound calls, StatsObjectAdded / Destroyed, ObjectDamage, CraftHitIgnored,
// RandomUpTo. Tools observe them through ext.h.
#pragma once
#include "ctx.h"

#include <map>
#include <set>
#include <string>
#include <vector>

namespace rt::track {

// guest thread, once per game frame (hle_GameFrameDelta), before the tools' frame: level changes, the cheats' story
// actions, the win of a mission in parts, freed objects dropped
void frame(double dt);
// right after frame, with the game's registers: the destroyObject queue (calls the game's own code)
void guestActions(Ctx& c);

// --- tracked objects ---
void noteCraft(u32 craft, const char* source);       // a craft seen (WeaponInit's r4, ...)
void noteObject(u32 obj, u32 cls, const char* source);  // world.spawn's objects, with their class
void noteCraftDestroy(u32 craft);                    // CraftDestroy's r3, before the game's code
void afterStateLoad();                               // a save state was loaded: the tracked objects start over
struct ObjectInfo {
    u32 ptr = 0, vtable = 0, cls = 0, scriptId = 0xFFFF;  // cls 0: unknown; scriptId 0xFFFF: none
    bool craft = false;
    std::string name;  // ext::objectName ("" unknown)
};
std::vector<ObjectInfo> trackedObjects();  // the live ones
// one live tracked object, by its address (false: not tracked or gone); handle != 0: the tracked object with that
// handle (+0x14) instead. A look-up, without building trackedObjects' whole list (names and all) for one object
bool trackedObject(u32 obj, ObjectInfo& out, u32 handle = 0);
u32 objectClass(u32 obj);  // a tracked object's class id (its level record's; 0 unknown)
bool isCraft(u32 obj);
bool isCraftVtable(u32 vtable);  // the vtable holds CraftDestroy
bool looksLikeObject(u32 p);     // a vtable at +0x80 in the game's code (or a world.spawn copy's)
// What the tracking knows of an object (for tools: every entry, live or destroyed, by address)
struct Tracked {
    u32 vtable = 0;
    std::string source;      // what showed it ("StatsObjectAdded", "world.spawn", ...)
    double firstSec = 0;     // when (seconds since the first game frame)
    bool destroyed = false;
    u32 cls = 0, record = 0;
    // from its level record (StatsObjectAdded's r5): the id the mission script names it by (0xFFFF none) and its own
    // scripts (run at its death / when hit)
    u32 scriptId = 0xFFFF, deathList = 0, hitList = 0;
};
const std::map<u32, Tracked>& objects();

// How a destroyed ship dies (Lua SHIP_DESTROY_INSTANT / SHIP_DESTROY_CRASH). Only AI fighters (Damage 7FCDF6B0: hit
// type 8 explodes on the spot, 9 dives down burning), TIEs (OBJtie*::Damage 7FCF70A4: its RandomUpTo(100) roll, broken
// apart in a fireball or falling to the ground) and the AT-ST (OBJatst::Damage 7FD15274: its RandomUpTo(100) roll,
// below 35 explodes, else the leg fall) have two ways to die; every other class dies its own way (type 7).
enum class DestroyMode { Instant = 0, Crash = 1 };
// destroyed at the next guestActions (the class's own Damage, or CraftDestroy for crafts)
void destroyObject(u32 obj, DestroyMode how = DestroyMode::Instant);
// hle RandomUpTo 7FC24294: a TIE's or the AT-ST's death roll while destroyObject forces one (true + the roll), else false
bool forcedDeathRoll(u32 lr, u32 n, u32& roll);

// --- the mission script ---
// Lua mission.get_part, mission_part / mission_flag: the original mission's part now (1, 2, ... by first sight per
// level; 0 none yet) and the names in debug\events.txt ("" unnamed)
int scriptPart();
std::string partName(int level, int part);
std::string flagName(int level, int flag);
std::string seqName(int level, int part, int cutscene);  // a cutscene of a part, else the part's name
// A trigger list: {u8 enabled, u8 conditions, u8 actions, 0} {u16 size words, 0} per trigger, then its records
// {u8 op, u8 words (with this one), args}: the conditions, then the actions
struct TrigInfo {
    u32 off, conds, acts, words;
    bool enabled;
    bool story = false;        // sets a flag or plays a cutscene
    bool endsMission = false;  // action 0x2F
};
std::vector<TrigInfo> walkTriggers(u32 list);
u32 conditionWords(u32 at, u32 conds, u32 words);  // how many words a trigger's conditions take
// "C11(0201) | A54(0102)": a trigger's records; tags gets [CUTSCENE n] [WIN] [FAIL] [COUNTER]
std::string describe(u32 list, const TrigInfo& t, std::string* tags);
// the trigger lists run in the last second, the one whose story triggers fired last first
std::vector<u32> runningLists();
// Waiting triggers of the running lists that move the mission on or end it, and objects whose death script does
struct WaitingEvent {
    u32 list, off;
    size_t index;
    std::string text;
    bool win;
    u32 obj = 0;  // a [DEATH] item: this object is destroyed (its own death script runs)
};
// held: triggers a tool holds (their enabled byte cleared): listed too, as "[HELD] ..."
std::vector<WaitingEvent> waitingEvents(const std::set<std::pair<u32, u32>>* held = nullptr);
// The trigger loses its conditions, so it fires the next time its list runs (only the script in memory changes).
// false: it fired meanwhile. why: for the log.
bool forceTrigger(u32 list, u32 off, const char* why);
// The mission's own win, now (each part in turn in a mission in parts)
void win();

}  // namespace rt::track
