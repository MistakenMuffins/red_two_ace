-- leveleditor\_lib\text: the shared libraries' texts (require "core.x": the LOAD MISSION window, ...).
-- Every mod and tool looks here second, after its own text folder (lang.h). English is en.lua.
-- A key missing in another language shows in English. %1 %2 ... are filled in by the program.
return {
    NOT_LOADED = "NOT LOADED: %1",
    NO_DESCRIPTION = "No description.",
    BY_AUTHOR = "By %1",
    CONFIRM = "CONFIRM",
    NO_MISSIONS_SAVED = "NO MISSIONS SAVED YET",
    LOAD_MISSION = "LOAD MISSION",
    HINT_CHOOSE = "CHOOSE",
    HINT_BACK = "BACK",
    BACK = "BACK",

    -- The libraries' own keys start with CORE_<LIBRARY>_ so they never clash with a tool's keys (its folder is
    -- searched first).

    -- core.objectives: objective types, sides, fail words, medals (the level editor and the played mission)
    CORE_OBJECTIVES_TYPE_DESTROY_ALL = "DESTROY ALL",
    CORE_OBJECTIVES_TYPE_DESTROY_ALL_TIP = "Every living craft (or everything) of a side.",
    CORE_OBJECTIVES_TYPE_DESTROY = "DESTROY TARGETS",
    CORE_OBJECTIVES_TYPE_DESTROY_TIP = "Picked objects, or parts of them (a Star Destroyer's shield generators ...).",
    CORE_OBJECTIVES_TYPE_PROTECT = "PROTECT",
    CORE_OBJECTIVES_TYPE_PROTECT_TIP = "Fails the moment one of them is down. With a time: done at that time if they still stand."
        .. "Fails the moment one of them is down. With a time: done at that time if they still stand.",
    CORE_OBJECTIVES_TYPE_REACH = "REACH AREA",
    CORE_OBJECTIVES_TYPE_REACH_TIP = "Done when the player flies into a trigger zone.",
    CORE_OBJECTIVES_TYPE_SURVIVE = "SURVIVE",
    CORE_OBJECTIVES_TYPE_SURVIVE_TIP = "Done when the mission clock reaches the time.",
    CORE_OBJECTIVES_TYPE_SCRIPT = "SCRIPT",
    CORE_OBJECTIVES_TYPE_SCRIPT_TIP = "Done or failed only by the mission graph or a Lua script.",
    CORE_OBJECTIVES_TYPE_COUNT = "DESTROY COUNT",
    CORE_OBJECTIVES_TYPE_COUNT_TIP = "Done when that many of a kind (a TIE, a bomber) or of a side are destroyed.",
    CORE_OBJECTIVES_TYPE_MUST = "MUST SURVIVE",
    CORE_OBJECTIVES_TYPE_MUST_TIP = "Red card: one of them down fails the mission at once. Never a goal.",
    CORE_OBJECTIVES_TYPE_INSIDE = "STAY INSIDE",
    CORE_OBJECTIVES_TYPE_INSIDE_TIP = "Red card: the player leaving the zone (5 s) fails the mission.",
    CORE_OBJECTIVES_TYPE_KEEPOUT = "KEEP OUT",
    CORE_OBJECTIVES_TYPE_KEEPOUT_TIP = "Red card: one of its objects (or any of a side) inside the zone fails the mission.",
    CORE_OBJECTIVES_TYPE_TIMELIMIT = "TIME LIMIT",
    CORE_OBJECTIVES_TYPE_TIMELIMIT_TIP = "Red card: the mission fails when the time is up.",
    CORE_OBJECTIVES_SIDE_REBEL = "REBEL",
    CORE_OBJECTIVES_SIDE_IMPERIAL = "IMPERIAL",
    CORE_OBJECTIVES_SIDE_ENEMY = "ENEMY",
    CORE_OBJECTIVES_FAIL_ALL_REBELS = "Failed to destroy all Rebels",
    CORE_OBJECTIVES_FAIL_ALL_IMPERIALS = "Failed to destroy all Imperials",
    CORE_OBJECTIVES_FAIL_ALL_ENEMIES = "Failed to destroy all enemies",
    CORE_OBJECTIVES_FAIL_LOST = "%1: lost",
    CORE_OBJECTIVES_AN_OBJECTIVE = "An objective",
    CORE_OBJECTIVES_FAIL_REACH = "Failed to reach the area",
    CORE_OBJECTIVES_FAIL_REACH_UNITS = "The units can no longer get there",
    CORE_OBJECTIVES_FAIL_DESTROYED = "%1: destroyed",
    CORE_OBJECTIVES_A_KEY_OBJECT = "A key object",
    CORE_OBJECTIVES_FAIL_LEFT_AREA = "You left the area",
    CORE_OBJECTIVES_FAIL_GOT_IN = "The enemy got through",
    CORE_OBJECTIVES_FAIL_OUT_OF_TIME = "You ran out of time",
    CORE_OBJECTIVES_FAIL_NAMED = "Failed: %1",
    CORE_OBJECTIVES_NOT_ENOUGH_DESTROYED = "not enough destroyed",
    CORE_OBJECTIVES_OBJECTIVE_N = "objective %1",
    CORE_OBJECTIVES_LOSE_LIVES_TEXT = "You were shot down",
    CORE_OBJECTIVES_LOSE_TIME_TEXT = "You ran out of time",
    CORE_OBJECTIVES_TOO_MUCH_TEXT = "too much text: shorten the names",
    CORE_OBJECTIVES_TIER_BRONZE = "BRONZE",
    CORE_OBJECTIVES_TIER_SILVER = "SILVER",
    CORE_OBJECTIVES_TIER_GOLD = "GOLD",
    CORE_OBJECTIVES_TIER_ACE = "ACE",
    CORE_OBJECTIVES_STAT_TIME = "Completion time",
    CORE_OBJECTIVES_STAT_TIME_TIP = "Mission time when it is won.",
    CORE_OBJECTIVES_STAT_KILLS = "Enemies destroyed",
    CORE_OBJECTIVES_STAT_KILLS_TIP = "Enemies the player destroyed.",
    CORE_OBJECTIVES_STAT_ACCURACY = "Shot accuracy",
    CORE_OBJECTIVES_STAT_ACCURACY_TIP = "Hits out of shots, in percent.",
    CORE_OBJECTIVES_STAT_FRIENDLIES = "Friendlies lost",
    CORE_OBJECTIVES_STAT_FRIENDLIES_TIP = "Friendly crafts and buildings lost.",
    CORE_OBJECTIVES_STAT_DEATHS = "Lives lost",
    CORE_OBJECTIVES_STAT_DEATHS_TIP = "Times the player was shot down.",
    CORE_OBJECTIVES_STAT_BONUS = "Bonus objectives",
    CORE_OBJECTIVES_STAT_BONUS_TIP = "BONUS objectives done.",
    CORE_OBJECTIVES_STAT_TARGETING = "Targeting computer",
    CORE_OBJECTIVES_STAT_TARGETING_TIP = "The game's targeting score, at least: 100 % less half a point a use of the targeting computer and 100 points a minute it was on (the stock medals' TARGETING).",
    CORE_OBJECTIVES_TYPE_A_NUMBER = "type a number",
    CORE_OBJECTIVES_TYPE_A_TIME = "type a number or m:ss",
    CORE_OBJECTIVES_TIER_EASIER = "%1 %2 is easier than %3",

    -- core.challenge: challenge map modes, bonuses, wave crafts
    CORE_CHALLENGE_CRAFT_TIE_FIGHTER = "TIE FIGHTER",
    CORE_CHALLENGE_CRAFT_TIE_INTERCEPTOR = "TIE INTERCEPTOR",
    CORE_CHALLENGE_CRAFT_TIE_BOMBER = "TIE BOMBER",
    CORE_CHALLENGE_CRAFT_TIE_ADVANCED = "TIE ADVANCED",
    CORE_CHALLENGE_CRAFT_STAR_DESTROYER = "STAR DESTROYER",
    CORE_CHALLENGE_CRAFT_IMPERIAL_TANKER = "IMPERIAL TANKER",
    CORE_CHALLENGE_CLASS_N = "CLASS %1",
    CORE_CHALLENGE_MODE_SURVIVAL = "SURVIVAL",
    CORE_CHALLENGE_MODE_SURVIVAL_TIP = "Pre-set waves from SURVIVAL WAVE trigger zones attack the objectives. Beat the last wave to win."
        .. "Pre-set waves from SURVIVAL WAVE trigger zones attack the objectives. Beat the last wave to win.",
    CORE_CHALLENGE_MODE_RACE = "RACE",
    CORE_CHALLENGE_MODE_RACE_TIP = "Coming later: a course of checkpoints and a finish line, against the clock.",
    CORE_CHALLENGE_MODE_ENDLESS = "ENDLESS",
    CORE_CHALLENGE_MODE_ENDLESS_TIP = "Coming later: an ever growing enemy force; how long do you last?",
    CORE_CHALLENGE_BONUS_CHOOSE = "CHOOSE 1 OF 3",
    CORE_CHALLENGE_BONUS_CHOOSE_TIP = "After each wave 3 cones appear: green HEALTH, red AMMO, blue REPAIR (the objectives). Fly through "
        .. "one; the others go. Each comes ahead of you, or where you placed a pickup of its colour (OBJECTS > "
        .. "PICKUPS).",
    CORE_CHALLENGE_BONUS_RANDOM = "RANDOM",
    CORE_CHALLENGE_BONUS_RANDOM_TIP = "After each wave one cone appears, a random one of HEALTH, AMMO or REPAIR: ahead of you, or at its "
        .. "placed pickup (OBJECTS > PICKUPS).",
    CORE_CHALLENGE_BONUS_OFF = "OFF",
    CORE_CHALLENGE_BONUS_OFF_TIP = "No bonus between waves.",
    CORE_CHALLENGE_KIND_HEALTH = "HEALTH",
    CORE_CHALLENGE_KIND_AMMO = "AMMO",
    CORE_CHALLENGE_KIND_REPAIR = "REPAIR",

    -- core.destroy: the parts a DESTROY can name
    CORE_DESTROY_WHOLE = "WHOLE OBJECT",
    CORE_DESTROY_WHOLE_TIP = "The object itself, as the editor's Destroy (a Star Destroyer: explosions along its hull, then the "
        .. "big one).",
    CORE_DESTROY_SHIELDS = "SHIELD GENERATORS",
    CORE_DESTROY_SHIELDS_TIP = "A Star Destroyer's two shield domes on top of its tower.",
    CORE_DESTROY_SHIELD_LEFT = "LEFT SHIELD GENERATOR",
    CORE_DESTROY_SHIELD_LEFT_TIP = "The tower's left shield dome.",
    CORE_DESTROY_SHIELD_RIGHT = "RIGHT SHIELD GENERATOR",
    CORE_DESTROY_SHIELD_RIGHT_TIP = "The tower's right shield dome.",
    CORE_DESTROY_BELLY = "BELLY DOME",
    CORE_DESTROY_BELLY_TIP = "The big dome under a Star Destroyer's hull.",
    CORE_DESTROY_BRIDGE = "BRIDGE",
    CORE_DESTROY_BRIDGE_TIP = "A Star Destroyer's command deck on top of its tower.",
    CORE_DESTROY_IONS = "ION CANNONS",
    CORE_DESTROY_IONS_TIP = "A Star Destroyer's ion cannons.",
    CORE_DESTROY_GUNS = "GUNS",
    CORE_DESTROY_GUNS_TIP = "A Star Destroyer's small turbolaser guns.",
    CORE_DESTROY_PARTS = "ALL PARTS",
    CORE_DESTROY_PARTS_TIP = "Every part of it that is an object of its own (the ship's hull stays).",
    CORE_DESTROY_PART_N = "PART %1",
    CORE_DESTROY_GONE = "#%1 (GONE)",
    CORE_DESTROY_STAR_DESTROYER = "Star Destroyer",
    CORE_DESTROY_CLASS_N = "CLASS %1",

    -- core.object_scripts: the scripts placed objects can carry
    CORE_OBJECT_SCRIPTS_LAND_TAKEOFF = "LAND / TAKE OFF",
    CORE_OBJECT_SCRIPTS_LAND_TAKEOFF_TIP = "Its line's bottom dot is the spot it sets down on, the top dot (HEIGHT over it) its flight node. "
        .. "Placed flying: it comes in from IN and lands on the spot. Placed LANDED: it waits there. A take off "
        .. "call (a script, or a RUN ACTION SCRIPT zone the player flies into) sends it up and out to END, where "
        .. "it is gone. Right-click it > SCRIPTS > SET LAND / TAKE OFF POINT; move IN / END in PATHS.",
    CORE_OBJECT_SCRIPTS_DEFEND = "DEFEND",
    CORE_OBJECT_SCRIPTS_DEFEND_TIP = "The flight group circles the object it guards at RADIUS and follows it wherever it goes; its "
        .. "fighters break off to fight enemies that come near, then fall back in. Pick what it guards: select "
        .. "the flight group and Shift + click the object.",
    CORE_OBJECT_SCRIPTS_DAMAGED = "DAMAGED SHIP",
    CORE_OBJECT_SCRIPTS_DAMAGED_TIP = "Shot up before the mission starts: some of its guns and its shield bubbles gone (a Star Destroyer), "
        .. "fires and smoke on its hull, less health. Its settings: right-click it > DAMAGED SHIP / FIRE DAMAGE.",
    CORE_OBJECT_SCRIPTS_ATTACK = "ATTACK",
    CORE_OBJECT_SCRIPTS_ATTACK_TIP = "As Ison Corridor's TIE groups: it rides its path while one group of its WAVE at a time hunts the "
        .. "player, then after AFTER seconds (or when 2 groups of the wave are shot down) the wave goes for its "
        .. "TARGETS in order, the next when one is gone; the last group left goes after the player. Select the "
        .. "flight group and Shift + click each target in order (again: takes it off).",
    CORE_OBJECT_SCRIPTS_HIDDEN = "HIDDEN FOR CUTSCENE",
    CORE_OBJECT_SCRIPTS_HIDDEN_TIP = "Not there in play until a cutscene (or the mission graph) calls it by its NAME: GRAPH + > SPAWN > "
        .. "HIDDEN. Then it appears where it is placed and rides its path from the start. In edit mode it stays "
        .. "as any object.",
    CORE_OBJECT_SCRIPTS_OBJECTIVE = "OBJECTIVE",
    CORE_OBJECT_SCRIPTS_OBJECTIVE_TIP = "One of a challenge map's objectives (LEVEL > MAP TYPE: CHALLENGE): the survival waves go for it, and "
        .. "losing the objectives loses the challenge. Also right-click it > OBJECTIVE.",
    CORE_OBJECT_SCRIPTS_DROP_CARGO = "DROP",
    CORE_OBJECT_SCRIPTS_DROP_CARGO_TIP = "Comes in from IN, drops its cargo on the spot under its line (the bottom dot), then flies on to END "
        .. "and is gone. Lander: DROP AT-AT (carried under it, let go in a fly-by, wakes on the ground). AT-ST "
        .. "lander: DROP AT-ST SLOW (lands, the box drops, an AT-ST walks out: the original game's) or FAST "
        .. "(Rebel Strike's fly-by: the box let go while moving). Right-click it > SCRIPTS; move IN / END in "
        .. "PATHS.",
    CORE_OBJECT_SCRIPTS_HARDPOINT = "HARD POINT",
    CORE_OBJECT_SCRIPTS_HARDPOINT_TIP = "It rides another object where it was put on it (the nearest one when ATTACH HARD POINT was clicked), "
        .. "turning with it, in edit mode and in play; it dies with it. Move it with G / R to change its spot. "
        .. "Right-click it > DETACH HARD POINT, or REMOVE here, lets it go.",
    CORE_OBJECT_SCRIPTS_RESPAWN_POINT = "RESPAWN POINT",
    CORE_OBJECT_SCRIPTS_RESPAWN_POINT_TIP = "Shot down, the player comes back at the respawn point closest to where they died, "
        .. "flying the way its arrow points. It counts only in the sequences it is in, and can't be seen in play.",
    CORE_OBJECT_SCRIPTS_WHEN = "WHEN CARD",
    CORE_OBJECT_SCRIPTS_WHEN_TIP = "It appears, or starts moving, only at its card's moment: ENTER, TIMER or EVENT, dropped on it from the card tray",
    CORE_OBJECT_SCRIPTS_POWER_UP = "POWER-UP",
    CORE_OBJECT_SCRIPTS_POWER_UP_TIP = "Challenge maps: between waves this cone may appear. Flying through it gives a random "
        .. "power-up for the next wave: 2X DAMAGE, 2X FIRE RATE, 2X SPEED, SLOW ENEMIES or a shield over an objective.",
    CORE_OBJECT_SCRIPTS_CRAFT_SWAP = "CRAFT SWAP",
    CORE_OBJECT_SCRIPTS_CRAFT_SWAP_TIP = "A ship-swap point, as in the original missions (Hoth's X-wings at Echo Base): the player "
        .. "flying through this cone changes to another craft, the wingmen too if you like. It shows blue in play. To have it "
        .. "appear later, add HIDDEN FOR CUTSCENE and call it from a cutscene or the mission graph.",
    CORE_OBJECT_SCRIPTS_TRACK_PLAYER = "TRACK PLAYER",
    CORE_OBJECT_SCRIPTS_TRACK_PLAYER_TIP = "An Academy searchlight: while the player's craft is within RANGE its beam turns onto it at SPEED, "
        .. "out of range it sweeps as before. It learns its turning from a few seconds of its own sweep first. "
        .. "Right-click it > SCRIPTS > TRACK PLAYER.",
    CORE_OBJECT_SCRIPTS_SHIELD = "SHIELD",
    CORE_OBJECT_SCRIPTS_SHIELD_TIP = "A see-through energy shield on this object: a DOME over it or a FLAT PLANE wall on its spot, its "
        .. "size, colour, opacity, edge glow and shimmer; SOLID stops shots and crafts. LINK: another object "
        .. "that keeps it up (destroyed in play: the shield goes down). Right-click it > SCRIPTS > SET AS "
        .. "SHIELD.",
    CORE_OBJECT_SCRIPTS_EXTRAS = "EXTRAS",
    CORE_OBJECT_SCRIPTS_EXTRAS_TIP = "Its own extras, off in custom levels until switched on: LIGHTS (its lamps, blinkers and beams, and "
        .. "the light they cast), FX (the fires it keeps burning by itself). Right-click it > EXTRAS.",
    CORE_OBJECT_SCRIPTS_PARTS_DELETED = "DELETED PARTS",
    CORE_OBJECT_SCRIPTS_PARTS_DELETED_TIP = "Parts you deleted off this object (its guns, ion cannons, shield bubbles). They stay gone in play, "
        .. "after Stop and in the saved map. REMOVE puts them all back.",

    -- core.actions: the ACTION list (cutscene graph, RUN ACTION SCRIPT zones)
    CORE_ACTIONS_BLOW_UP = "Blow up (explosions run along the hull, then the big one)",
    CORE_ACTIONS_ION_SHOCK = "Ion shock (blue sparks, stunned)",
    CORE_ACTIONS_DIVE_ON_FIRE = "Dive down on fire",
    CORE_ACTIONS_ROCK = "Rock the ship (a jolt that settles back)",
    CORE_ACTIONS_PLAY_EFFECT = "Play an effect on it (OPTIONS: effect, scale, at = right up nose)",
    CORE_ACTIONS_BARRAGE = "Laser barrage from a point",
    CORE_ACTIONS_SUPERLASER = "Death Star superlaser at it",
    CORE_ACTIONS_TARGET_FIRE = "Targeted fire (every gun on one target)",
    CORE_ACTIONS_WEATHER = "Weather (OPTIONS: type rain / snow / none, amount, fade)",
    CORE_ACTIONS_WEATHER_NONE = "Weather: none (clears)",
    CORE_ACTIONS_WEATHER_PRESET = "Weather: %1, %2",
    CORE_ACTIONS_DESTROY = "Destroy it (OPTIONS: part, delay, effects)",
    CORE_ACTIONS_DESTROY_SHIELDS = "Destroy: its shield generators (a Star Destroyer's tower domes)",
    CORE_ACTIONS_DESTROY_BRIDGE = "Destroy: its bridge (a Star Destroyer's command deck)",
    CORE_ACTIONS_DESTROY_IONS = "Destroy: its ion cannons",
    CORE_ACTIONS_DESTROY_GUNS = "Destroy: its guns",
    CORE_ACTIONS_DESTROY_OBJECTS = "Destroy objects (OPTIONS: targets = 12/15:shields, delay, effects)",
    CORE_ACTIONS_FOCUS_CANNON = "B-wing focus cannon at AT (OPTIONS: fire_time, from, to, width, glow, colour, fires, damage, "
        .. "hold_fire)",
    CORE_ACTIONS_HYPERSPACE_OUT = "Hyperspace jump away (OPTIONS: delay, time, distance, colour)",

    -- core.stats_panel: the EDIT STATS window
    CORE_STATS_PANEL_TITLE = "EDIT STATS",
    CORE_STATS_PANEL_TAB_TIP = "The %1 stats.",
    CORE_STATS_PANEL_TAB_TIP_CHANGED = "The %1 stats (* = some changed).",
    CORE_STATS_PANEL_CLOSE_TIP = "Close EDIT STATS.",
    CORE_STATS_PANEL_CLOSE = "CLOSE",
    CORE_STATS_PANEL_PICK_ONE = "%1: PICK ONE",
    CORE_STATS_PANEL_CLICK_ONE = "%1: CLICK ONE",
    CORE_STATS_PANEL_BACK = "BACK",
    CORE_STATS_PANEL_BACK_TIP = "Back to the stats.",
    CORE_STATS_PANEL_CHOICE_TIP_LIST = "%1Its own: %2. Click: the list.",
    CORE_STATS_PANEL_CHOICE_TIP_NEXT = "%1Its own: %2. Click: the next one.",
    CORE_STATS_PANEL_NUMBER_TIP = "%1Its own: %2. Click, type, Enter.",
    CORE_STATS_PANEL_NOT_A_NUMBER = "NOT A NUMBER: %1",
    CORE_STATS_PANEL_PAGE_NEXT = "PAGE %1 OF %2: NEXT",
    CORE_STATS_PANEL_PAGE_TIP = "The rest of this tab.",
    CORE_STATS_PANEL_RESET_TAB = "RESET %1",
    CORE_STATS_PANEL_RESET_TAB_TIP = "This tab's stats back to its own.",
    CORE_STATS_PANEL_TAB_RESET_DONE = "%1 BACK TO ITS OWN",
    CORE_STATS_PANEL_RESET_ALL = "RESET ALL",
    CORE_STATS_PANEL_RESET_ALL_TIP = "Every stat back to its own.",
    CORE_STATS_PANEL_ALL_RESET_DONE = "BACK TO ITS OWN STATS",
    CORE_STATS_PANEL_OBJECT = "OBJECT",
    CORE_STATS_PANEL_PLAYER_NOTE_SHORT = "FULL HEALTH / FIRE RATE: FROM YOUR NEXT CRAFT",
    CORE_STATS_PANEL_PLAYER_NOTE = "FULL HEALTH AND FIRE RATE COUNT FROM YOUR NEXT CRAFT",
    CORE_STATS_PANEL_HELP_ONLY_THIS = "CLICK A NUMBER, TYPE, ENTER. ONLY THIS ONE.",
    CORE_STATS_PANEL_HELP = "CLICK A NUMBER, TYPE, ENTER",

    -- core.sequences, core.spawner, core.flyby, core.weather, core.zones
    CORE_SEQUENCES_DEFAULT_NAME = "SEQUENCE %1",
    CORE_SEQUENCES_TOO_MANY = "too many objects with their own sequences",
    CORE_SEQUENCES_TOO_MANY_SPOTS = "too many carried objects in one sequence",
    CORE_SPAWNER_CHASE_TRANSPORT = "TRANSPORT",
    CORE_SPAWNER_CHASE_BLOCKADE = "BLOCKADE RUNNER",
    CORE_SPAWNER_CHASE_FRIGATE = "FRIGATE",
    CORE_SPAWNER_CHASE_ANY = "ANY",
    CORE_FLYBY_MIXED = "MIXED",
    CORE_FLYBY_FIGHTER = "FIGHTER",
    CORE_FLYBY_INTERCEPTOR = "INTERCEPTOR",
    CORE_FLYBY_BOMBER = "BOMBER",
    CORE_ORDER_VOICES_HOTH_ATST = "HOTH (AT-STS)",
    CORE_ORDER_VOICES_HOTH_ATAT = "HOTH (AT-ATS)",
    CORE_ORDER_VOICES_IMPERIAL = "IMPERIAL (VADER)",
    CORE_WEATHER_NONE = "NONE",
    CORE_WEATHER_NONE_TIP = "Clears: what falls fades out, then stops.",
    CORE_WEATHER_LIGHT = "LIGHT",
    CORE_WEATHER_LIGHT_TIP = "Drizzle, or a few snow flakes.",
    CORE_WEATHER_MEDIUM = "MEDIUM",
    CORE_WEATHER_MEDIUM_TIP = "Steady rain or snow.",
    CORE_WEATHER_HEAVY = "HEAVY",
    CORE_WEATHER_HEAVY_TIP = "A rain storm, or a blizzard.",
    CORE_ZONES_GROUND = "GROUND",
    CORE_ZONES_SPACE = "SPACE",
    CORE_ZONES_UPPER_CLOUDS = "UPPER CLOUDS",
    CORE_ZONES_LOWER_CLOUDS = "LOWER CLOUDS",
}
