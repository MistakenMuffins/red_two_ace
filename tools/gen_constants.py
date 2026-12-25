#!/usr/bin/env python3
"""Generates Red Two's named constants (crafts, states, upgrades, ships, weapons, music, sounds, levels) for mods and engine code.

Run it again whenever the name files change, so the constants stay in sync with them:

    python tools\\gen_constants.py

It reads (paths can be changed with --names / --sounds):
    debug\\names.txt    the debug overlay's names: "class 0xNN ? = Name" lines -> objects.*
    debug\\sounds.txt   the sounds thread's names: "song G/S ..." lines -> music.*, "sfx ID ..." -> sfx.* and the sound list
and the fixed lists below (player crafts, levels), and writes:
    src\\runtime\\game_constants.h   constexpr values + name tables (C++; lua_constants.cpp builds the Lua tables from it)
    API\\CONSTANTS.md                the full list for modders (every research / API .md lives in API\\, 2026-11-29)

A constant's name is made from the name in the file (upper case, words joined by _, a trailing ?
and anything in brackets dropped, a leading THE dropped, roman numerals I-V as digits), unless
OVERRIDES below gives one. Once mods use a name, keep it: renaming a line in names.txt renames the
constant, so add an override with the old name when you rename something.
"""
import argparse
import os
import re
import sys

# ---- fixed lists ------------------------------------------------------------------------------------
# The sound table's entries (FINDINGS.md of the sound catalog: 0x7FDDBF30, 522 x 12 bytes; id 0 is empty).
SOUND_COUNT = 522
# Player crafts: the craft index (craft+0x368, PLAYERconfigEntry table, hardcoded-values/VALUES.md).
# The Lua names match craft_swap.cpp's (player.swap_craft takes either).
CRAFTS = [
    (0, "XWING", "X-wing", "xwing"),
    (1, "BWING", "B-wing", "bwing"),
    (2, "AWING", "A-wing", "awing"),
    (3, "CLOUD_CAR", "Cloud car", "cloudcar"),
    (4, "SNOWSPEEDER", "Snowspeeder", "speeder"),
    (5, "YWING", "Y-wing", "ywing"),
    (6, "MILLENNIUM_FALCON", "Millennium Falcon", "falcon"),
    (7, "FALCON_GUN_TURRET", "Falcon gun turret (crashes when swapped to)", "falcongun"),
    (8, "TIE_FIGHTER", "TIE fighter", "tie"),
    (9, "VADER_TIE", "Vader's TIE", "vader"),
    (10, "T16_SKYHOPPER", "T-16 Skyhopper", "t16"),
    (11, "IMPERIAL_SHUTTLE", "Imperial shuttle", "shuttle"),
    (12, "SLAVE_I", "Slave I", "slave1"),
    (13, "NABOO_STARFIGHTER", "Naboo starfighter", "nsf"),
    (14, "RUDI", "Rudi (the bonus car)", "rudi"),
]

# Player craft states: craft+0x370 (the play-testing, 2026-11-28; debug-overlay FINDINGS.md).
# 9 is ours: the landing mod's state (craft_land.cpp, planned). The game never writes 9 itself.
CRAFT_STATES = [
    (0, "FLYING", "Flying (normal control)"),
    (1, "DESTROYED", "Destroyed: exploding (CraftDestroy)"),
    (2, "DEAD", "Dead, before the respawn (PlayerDeathCheck takes a life)"),
    (3, "DOCKING", "Docking cutscene"),
    (4, "UNDOCKING", "Undocking cutscene"),
    (5, "DOCKED", "Between docking and undocking (the craft swap logo runs here)"),
    (6, "OUT_OF_BOUNDS", "Out of bounds: autopilot turns the craft back"),
    (7, "CUTSCENE", "Other cutscene"),
    (8, "RESPAWN", "Respawn fly-in"),
    (9, "LAND", "Landed / landing / taking off (mod state, PLAYERCRAFT_STATE_LAND; landing mod only)"),
]

# Levels: the lvlPackNN number game.load_level takes (the runs, 2026-11-29).
LEVELS = [
    (0, "TATOOINE_TRAINING", "Tatooine training"),
    (1, "DEATH_STAR_ATTACK", "Death Star Attack"),
    (2, "ISON_CORRIDOR_AMBUSH", "Ison Corridor Ambush"),
    (3, "BATTLE_OF_HOTH", "Battle of Hoth"),
    (4, "PRISONS_OF_THE_MAW", "Prisons of the Maw"),
    (5, "RAZOR_RENDEZVOUS", "Razor Rendezvous"),
    (6, "VENGEANCE_ON_KOTHLIS", "Vengeance on Kothlis"),
    (7, "IMPERIAL_ACADEMY_HEIST", "Imperial Academy Heist"),
    (8, "RAID_ON_BESPIN", "Raid on Bespin"),
    (9, "BATTLE_OF_ENDOR", "Battle of Endor"),
    (10, "STRIKE_AT_THE_CORE", "Strike at the Core"),
    (11, "DEATH_STAR_ESCAPE", "Death Star Escape"),
    (12, "ASTEROID_CHASE", "The asteroid chase"),
    (13, "SOUND_TEST_SCENE", "The sound test scene (a TIE flying past; pausing crashes)"),
    (14, "STRIKE_AT_THE_CORE_ENDING", "Strike at the Core ending cutscene, then the medal screen (crashes)"),
    (15, "ENDURANCE", "Endurance"),
    (16, "VADERS_DEATH_STAR", "Vader's Death Star"),
]

# Menu sounds the Lua API already had (kept so old mods keep working), beside the ones from sounds.txt.
SFX_FIXED = [
    (0x1E1, "SELECT", "Menu select (picking a row)"),
    (0x1E2, "BACK", "Menu back"),
    (0x1E3, "ACCEPT", "Accept"),
    (0x1E4, "REJECT", "Reject"),
    (0x1E5, "MOVE", "Menu cursor move"),
]

# Names given by hand (by kind and id) where the made-up one would be unclear or would clash.
OVERRIDES = {
    "object": {
        0x23: "TIE_FIGHTER",
        0x25: "TIE_INTERCEPTOR",
        0x26: "TIE_BOMBER",
        0x27: "VADER_TIE",
        0x34: "DEATH_STAR_2_TURRET",
        0x4D: "TATOOINE_BUILDING",
        0x54: "MAW_BUILDING",
        0x56: "MAW_SPACE_GUN_TURRET",
        0x64: "MEDICAL_FRIGATE_ENDOR",
        0x6A: "IMPERIAL_TANKER",           # (the game's own class: OBJimperialTanker)
        0x6B: "ISON_DEBRIS",
        0x6E: "XWING_ENDOR",
        0x6F: "YWING_ENDOR",
        0x71: "MILLENNIUM_FALCON",
        0x73: "T16_SKYHOPPER",
        0x78: "AWING_ENDOR",
        0x87: "FLIGHT_GROUP",
        0x9E: "BESPIN_SPAWN_POINT",
        0xA1: "IMPERIAL_LANDING_SHUTTLE",
        0xA2: "ATST_LANDING_SHUTTLE",      # (OBJimperialATSTLander)
        0x72: "MILLENNIUM_FALCON_2",
        0x79: "BWING_SQUADRON",
        0x7B: "SNOWSPEEDER_SQUADRON",
        0x7C: "TIE_FIGHTER_SQUADRON",
    },
    "music": {
        59: "IMPERIAL_MARCH_2",
        90: "BATTLE_OF_ENDOR_CUTSCENE_2_ARRANGED",
    },
    "sfx": {},
}

ROMAN = {"I": "1", "II": "2", "III": "3", "IV": "4", "V": "5"}
SPELLING = {"RENDEVOUS": "RENDEZVOUS", "INTERCEPTER": "INTERCEPTOR", "TATOONIE": "TATOOINE"}  # (names stay as in the files)


def const_name(label):
    s = re.sub(r"\([^)]*\)?", " ", label)          # (anything in brackets), also an unclosed one
    s = s.replace("&", " AND ").replace("'", "").replace("-", "")
    s = re.sub(r"[^A-Za-z0-9]+", " ", s).strip()
    words = [w.upper() for w in s.split()]
    if words and words[0] == "THE":
        words = words[1:]
    words = [SPELLING.get(w, ROMAN.get(w, w)) for w in words]
    name = "_".join(words) or "UNNAMED"
    if name[0].isdigit():
        name = "N" + name
    return name


def clean_label(label):
    return re.sub(r"\s+", " ", label.strip())


def read_lines(path):
    try:
        with open(path, encoding="utf-8", errors="replace") as f:
            return f.read().splitlines()
    except OSError as e:
        sys.exit(f"gen_constants: cannot read {path}: {e}")


def read_objects(path):
    out = {}
    for line in read_lines(path):
        m = re.match(r"\s*class\s+0x([0-9A-Fa-f]+)\s*[?>]?\s*=\s*(.+?)\s*$", line)
        if m:
            out[int(m.group(1), 16)] = clean_label(m.group(2))   # (a later line wins, as in the overlay)
    return [(cls, label) for cls, label in sorted(out.items())]


def read_sounds(path):
    songs, sfx, catalog = {}, {}, {}
    merged = False  # (in merge_sound_catalog.py's block: the browser's list only, no constants)
    for line in read_lines(path):
        if line.startswith("# ---- Sound catalog"):
            merged = True
        elif line.startswith("# ---- end of the sound catalog"):
            merged = False
        body, _, note = line.partition("#")
        m = re.match(r"\s*song\s+(\d+)/(\d+)\s+(\S+)\s+(.+?)\s*$", body)
        if m:
            group, song, cat, label = int(m.group(1)), int(m.group(2)), m.group(3), clean_label(m.group(4))
            cue = re.search(r"cue\s+(\d+)", note)
            songs[song] = (song, group, int(cue.group(1)) if cue else -1, cat.split("/")[-1], label)
            continue
        m = re.match(r"\s*sfx\s+(0x[0-9A-Fa-f]+|\d+)\s+(\S+)\s+(.+?)\s*$", body)
        if m:
            if not merged:
                sfx[int(m.group(1), 0)] = clean_label(m.group(3))
            catalog.setdefault(int(m.group(1), 0), (m.group(2), clean_label(m.group(3))))  # (the first line wins)
    return [songs[k] for k in sorted(songs)], sorted(sfx.items()), [(i,) + catalog[i] for i in sorted(catalog) if i < SOUND_COUNT]


def unique(entries, kind):
    """entries: [(id, label)] -> [(id, NAME, label)] with unique names (overrides first, then _2, _3)."""
    used, out = {}, []
    for ident, label in entries:
        name = OVERRIDES.get(kind, {}).get(ident) or const_name(label.rstrip("?"))
        if kind == "music" and label.lower().startswith("unlisted"):
            name = f"UNLISTED_{ident}"
        base, n = name, 2
        while name in used:
            name, n = f"{base}_{n}", n + 1
        used[name] = ident
        out.append((ident, name, label))
    return out



# ---- more fixed lists (the list, 2026-11-30) ------------------------------------------------------
# The game's own class for every object class the factory builds (LevelObjectSpawn 0x7FC2030C, jump table
# 0x7FDBC6F0 over classes 10..169), read from main.dol 2026-11-30: each case's constructor stores the
# vtable of the class named in classes.txt (RTTI). Classes the name files don't name get a constant
# made from this (OBJstarDestroyer -> STAR_DESTROYER). Generic ones (OBJsimple ...) are left out.
GAME_CLASSES = {
    0x0A: "OBJcraftSelect", 0x23: "OBJtieFighter", 0x24: "OBJtieFighter", 0x25: "OBJtieFighter",
    0x26: "OBJtieFighter", 0x27: "OBJtieVader", 0x28: "OBJstarDestroyer", 0x2A: "OBJsdShieldGen",
    0x2B: "OBJsdComDeck", 0x2C: "OBJsdIonCannon", 0x2D: "OBJsdIonCannon", 0x2E: "OBJsdSmallGun",
    0x2F: "OBJsdSmallGun", 0x30: "OBJdeathStarTurret", 0x31: "OBJdsObstacle", 0x32: "OBJdsDeflectorTower",
    0x33: "OBJdsExhaust", 0x35: "OBJds2Core", 0x37: "OBJds2Fire", 0x38: "OBJturboLaserTurret",
    0x39: "OBJbespinBridge", 0x3A: "OBJbespinBalloon", 0x3B: "OBJbespinBalloonEngine", 0x3C: "OBJbespinGasPlatform",
    0x3D: "OBJbespinGasContainer", 0x3E: "OBJbespinPowerGenerator", 0x3F: "OBJhothCannon", 0x40: "OBJhothTripodRebel",
    0x41: "OBJhothTripodImperial", 0x42: "OBJhothTripodImperialCarry", 0x43: "OBJhothIonCannon", 0x44: "OBJhothTurret",
    0x45: "OBJhothGenerator", 0x46: "OBJhothCrates", 0x47: "OBJhothIndestructible", 0x48: "OBJhothObservationTower",
    0x49: "OBJimperialTripod", 0x4A: "OBJimperialTripodCarry", 0x4B: "OBJrebelTripod", 0x4C: "OBJrebelTripodCarry",
    0x50: "OBJtatooineDewback", 0x53: "OBJtatooineC3PO", 0x54: "OBJmawBase", 0x55: "OBJmawTrainEngine",
    0x56: "OBJmawGunSphere", 0x57: "OBJmawGunTower", 0x58: "OBJmawShieldGen", 0x5A: "OBJacademyAABuilding",
    0x5B: "OBJacademyPlatform", 0x5C: "OBJacademyRadar", 0x5D: "OBJacademySearchLight", 0x5E: "OBJacademyRadioTower",
    0x5F: "OBJacademyShuttlePlatform", 0x60: "OBJyavinTemple", 0x61: "OBJyavinTempleDoor", 0x62: "OBJyavinRebelTurret",
    0x64: "OBJcapitalShip", 0x65: "OBJrebelCruiserIson", 0x66: "OBJblockadeRunner", 0x67: "OBJrebelTransport",
    0x68: "OBJcapitalShip", 0x69: "OBJcalamariHeadquarter", 0x6A: "OBJimperialTanker", 0x6B: "OBJspaceDebris",
    0x6C: "OBJaWing", 0x6D: "OBJbWing", 0x6E: "OBJxWing", 0x6F: "OBJyWing",
    0x70: "OBJsnowSpeeder", 0x71: "OBJfalcon", 0x72: "OBJfalcon", 0x73: "OBJskyhopper",
    0x74: "OBJcloudCar", 0x75: "OBJimperialShuttle", 0x76: "OBJattached", 0x77: "OBJxWing",
    0x78: "OBJaWing", 0x79: "OBJbWing", 0x7A: "OBJyWing", 0x7B: "OBJsnowSpeeder",
    0x7C: "OBJtieFighter", 0x7D: "OBJrebelSnowTrooper", 0x7E: "OBJrebelPilot", 0x7F: "OBJrebelAssaultTrooper",
    0x80: "OBJimperialSnowTrooper", 0x81: "OBJimperialStormDancer", 0x82: "OBJimperialStormTrooper", 0x83: "OBJimperialOfficer",
    0x84: "OBJimperialTiePilot", 0x85: "OBJwomprat", 0x86: "OBJdummy", 0x87: "OBJflock",
    0x8E: "OBJcutsceneMine", 0x94: "OBJhangar", 0x95: "OBJhangarPilot", 0x96: "OBJhangarCraft",
    0x97: "OBJhangarDecoration", 0x99: "OBJasteroid", 0x9B: "OBJatat", 0x9C: "OBJatst",
    0x9D: "OBJatpt", 0x9F: "OBJprobeDroid", 0xA0: "OBJspaceSlug", 0xA1: "OBJimperialLander",
    0xA2: "OBJimperialATSTLander", 0xA8: "OBJcutsceneVideoObj", 0xA9: "OBJcutsceneLogoObj",
}

# Ship groups (2026-11-30): object class ids; each takes its name from the objects table.
FRIENDLY_SHIPS = [0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x72, 0x73, 0x77, 0x78, 0x79, 0x7A, 0x7B]
FRIENDLY_CAPITAL = [0x64, 0x65, 0x66, 0x67, 0x68, 0x69]
ENEMY_SHIPS = [0x23, 0x24, 0x25, 0x26, 0x27, 0x7C, 0x74, 0x75, 0xA1, 0xA2]
ENEMY_CAPITAL = [0x28, 0x6A]

# Game state: the word at 0x7FDE8668 (debug_overlay.cpp, craft_swap.cpp). game.state() reads it.
GAME_STATES = [
    (0, "PLAYING", "Playing (flying the mission)"),
    (1, "LOADING_OR_CUTSCENE", "Loading or a cutscene"),
    (2, "PAUSED", "Paused"),
    (3, "FRONT_END", "In the front-end menus"),
]

# Menu state: the front end's screen number (byte 0x800962EF, menu.current()). MENU-SYSTEM.md.
MENU_STATES = [
    (0, "LICENSE", "License text"), (1, "EMPTY_1", "Empty stub"), (2, "EMPTY_2", "Empty stub"),
    (3, "LUA_SCREEN", "Empty stub: hosts the Lua mods' own screens"),
    (4, "MAIN", "Main menu"), (5, "ATTRACT_DEMO", "Attract demo movie"), (6, "OPTIONS", "Options"),
    (7, "ROGUE_LEADERS", "Rogue Leaders"), (8, "PASSCODES", "Passcodes"), (9, "GAME_SETTINGS", "Game Settings"),
    (10, "GAME_SETTINGS_DEFAULTS", "Game Settings: restore defaults?"), (11, "VIDEO_SETTINGS", "Video Settings"),
    (12, "VIDEO_CONFIRM", "Progressive scan confirm"), (13, "VIDEO_CONFIRM_2", "Progressive scan confirm (second)"),
    (14, "VIDEO_SETTINGS_DEFAULTS", "Video Settings: restore defaults?"), (15, "SOUND_SETTINGS", "Sound Settings"),
    (16, "VOLUME_SLIDER", "Volume slider"), (17, "SOUND_SETTINGS_DEFAULTS", "Sound Settings: restore defaults?"),
    (18, "SPECIAL_FEATURES", "Special Features"), (19, "TEASER", "Teaser trailer"), (20, "ARTWORK", "Art gallery"),
    (21, "PRESS_START", "Press Start / load warning"), (22, "COPYRIGHT", "Copyright screen"),
    (23, "SAVE_SELECT", "Save select"), (24, "SAVE_NAME_ENTRY", "Save name entry (3 letters)"),
    (25, "ARE_YOU_SURE", "Are you sure? Yes / No"), (26, "ERASE_CONFIRM", "Erase confirm"),
    (27, "SELECT_MISSION", "Select Mission"), (28, "MISSION_COMPLETE", "Mission complete (tally, medal, save)"),
    (29, "MISSION_FAILED", "Mission failed"), (30, "MISSION_RESULTS", "Mission result display"),
    (31, "TRAINING_RESULT", "Training result"), (32, "ACE_AWARD", "Ace medal award"),
    (33, "TRAINING_END", "Placeholder when training ends"), (34, "GAME_OVER", "Game over (out of lives)"),
    (35, "CREDITS", "Credits"), (36, "SOUND_TEST", "Sound test (TIE flying past)"),
    (37, "ENDING_CUTSCENE", "Strike at the Core ending cutscene"),
]

# Tech upgrades: the upgrade type a pickup gives (script action 0x1F, 0-10) -> (byte, bit) in the
# owned-upgrade table 0x80095E40 (UpgradeFlagSet? 7FC38B64), same layout as the pilot save +0x4B.
# Only 0 (lasers, byte 4) and 1 (shields, byte 5) are confirmed; the rest are named from the game's
# upgrade list by guess (two bits per weapon byte: advanced, homing). One pickup recording each settles it.
TECH_UPGRADES = [
    (0, "ADVANCED_LASERS", "Advanced Lasers (byte 4 bit 1)", 4, 1),
    (1, "ADVANCED_SHIELDS", "Advanced Shields (byte 5 bit 1)", 5, 1),
    (2, "ADVANCED_CONCUSSION_MISSILES", "Advanced Concussion Missiles? (byte 2 bit 1)", 2, 1),
    (3, "HOMING_CONCUSSION_MISSILES", "Homing Concussion Missiles? (byte 2 bit 2)", 2, 2),
    (4, "ADVANCED_PROTON_TORPEDOES", "Advanced Proton Torpedoes? (byte 0 bit 1)", 0, 1),
    (5, "HOMING_PROTON_TORPEDOES", "Homing Proton Torpedoes? (byte 0 bit 2)", 0, 2),
    (6, "ADVANCED_CLUSTER_MISSILES", "Advanced Cluster Missiles? (byte 1 bit 1)", 1, 1),
    (7, "HOMING_CLUSTER_MISSILES", "Homing Cluster Missiles? (byte 1 bit 2)", 1, 2),
    (8, "ADVANCED_PROTON_BOMBS", "Advanced Proton Bombs? (byte 3 bit 1)", 3, 1),
    (9, "ADVANCED_SPREAD_BOMBS", "Advanced Spread Bombs? (byte 3 bit 2)", 3, 2),
    (10, "ADVANCED_TARGETING_COMPUTER", "Advanced Targeting Computer? (byte 6 bit 1)", 6, 1),
]

# Secondary weapons: the projectile's class, by its vtable (the object's +0x80, as the craft vtable
# is a craft's type id). classes.txt; WeaponUpdate 0x7FC39BF0 fires homing (0x7FC70EB4) or dumb (0x7FC70A6C).
SECONDARY_WEAPONS = [
    (0x7FDC904C, "PROTON_TORPEDO", "Proton torpedo (WPNProtonTorpedo)"),
    (0x7FDC8FE4, "HOMING_PROTON_TORPEDO", "Homing proton torpedo (WPNHomingProtonTorpedo)"),
    (0x7FDC8F20, "CONCUSSION_MISSILE", "Concussion missile (WPNConcussionMissile)"),
    (0x7FDC8EB8, "HOMING_CONCUSSION_MISSILE", "Homing concussion missile (WPNHomingConcussionMissile)"),
    (0x7FDC8E10, "CLUSTER_MISSILE", "Cluster missile (WPNClusterMissile)"),
    (0x7FDC8DA0, "HOMING_CLUSTER_MISSILE", "Homing cluster missile (WPNHomingClusterMissile)"),
    (0x7FDC9170, "BOMB", "Bomb (WPNBomb)"),
]


def camel_const(cls_name):
    s = cls_name[3:] if cls_name.startswith("OBJ") else cls_name
    s = re.sub(r"([a-z0-9])([A-Z])", r"\1_\2", s)
    return s.upper()


def build_objects(names_path):
    named = dict(read_objects(names_path))
    rows = []
    for cls in sorted(set(named) | set(GAME_CLASSES)):
        game = GAME_CLASSES.get(cls)
        if cls in named:
            label = named[cls] + (f" ({game})" if game else "")
            rows.append((cls, label, None))
        else:
            rows.append((cls, f"{game} (the game's class name)", camel_const(game)))
    used, out = {}, []
    # the name files' names first, so a made-up one never takes a hand-given name
    for pass_named in (True, False):
        for cls, label, made in rows:
            if (made is None) != pass_named:
                continue
            name = OVERRIDES["object"].get(cls) or made or const_name(label.split(" (OBJ")[0].rstrip("?"))
            base, n = name, 2
            while name in used:
                name, n = f"{base}_{n}", n + 1
            used[name] = cls
            out.append((cls, name, label))
    return sorted(out)


def cstr(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


# Every table: (lua name, its other Lua name or None, C++ namespace / array, rows, value format, what the numbers are, taken by, note)
def tables(crafts, objects, sfx, levels):
    obj = {c: (n, l) for c, n, l in objects}
    group = lambda ids: [(c, obj[c][0], obj[c][1]) for c in ids if c in obj]
    hexf = lambda v: f"0x{v:02X}"
    return [
        ("playable_crafts", "crafts", "playable_crafts", [(i, n, l) for i, n, l, _ in crafts], str,
         "player craft index 0-14 (craft+0x368)", "the ship swap (`player.swap_craft`, coming)",
         "`playable_crafts.lua_name(playable_crafts.YWING)` gives the swap code's name (`\"ywing\"`)."),
        ("playercraft_state", "craft_states", "playercraft_state", CRAFT_STATES, str,
         "player craft state 0-9 (craft+0x370)", "`player.state`, `player.land` (coming, landing mod)",
         "0-8 are the game's own; 9 `LAND` (C++ `PLAYERCRAFT_STATE_LAND`) is the landing mod's."),
        ("game_state", None, "game_state", GAME_STATES, str,
         "the game's state 0-3 (word 0x7FDE8668)", "`game.state()`", None),
        ("menu_state", None, "menu_state", MENU_STATES, str,
         "front-end screen 0-37 (byte 0x800962EF)", "`menu.current()`, `menu.go` (the safe ones: `menu.SCREEN`)",
         "Opening screens out of their flow can crash (28-34 need mission stats): `menu.go` only takes the safe ones."),
        ("tech_upgrades", None, "tech_upgrades", [(i, n, l) for i, n, l, _, _ in TECH_UPGRADES], str,
         "upgrade type 0-10 (what a pickup gives, script action 0x1F)", "`profile.upgrade` (profile thread)",
         "Only lasers and shields are confirmed; names ending in ? in the label are guesses (one pickup recording each settles them)."),
        ("music", None, None, None, str, "MusyX song id 0-126", "[music.play](LUA-API.md#music), a screen's `music`", None),
        ("sound", "sfx", "sound", sfx, lambda v: f"0x{v:03X} ({v})",
         "sound id 0-521", "`sfx.play` / `sound.play`, an item's `sound`",
         "The hand-named sounds; every id 0-521 works, and the SOUND BROWSER (`ui.pick{kind = \"sound\"}`) lists all of them."),
        ("friendly_ships", None, "friendly_ships", group(FRIENDLY_SHIPS), hexf,
         "object class id (same numbers as `objects`)", "spawning (coming)", "Rebel fighters, including the squadron (wingmen) classes."),
        ("friendly_capital", None, "friendly_capital", group(FRIENDLY_CAPITAL), hexf,
         "object class id", "spawning (coming)", "Rebel capital ships."),
        ("enemy_ships", None, "enemy_ships", group(ENEMY_SHIPS), hexf,
         "object class id", "spawning (coming)", "Imperial fighters, shuttles and landers (the cloud car is here: Bespin's attack you)."),
        ("enemy_capital", None, "enemy_capital", group(ENEMY_CAPITAL), hexf,
         "object class id", "spawning (coming)", "Imperial capital ships. 0x29 is built like the Star Destroyer but its class isn't known yet."),
        ("secondary_weapon", None, "secondary_weapon", SECONDARY_WEAPONS, lambda v: f"0x{v:08X}",
         "the projectile's class (its vtable, object +0x80)", "telling missiles apart (coming)", None),
        ("objects", None, "objects", objects, hexf,
         "object class id (level record u16 +0)", "spawning (coming)",
         "Every class: the names from `debug\\names.txt`, the rest from the game's own class names. "
         "Spawning only works for classes the current level already has."),
        ("levels", None, "levels", levels, str, "level number 0-16 (lvlPackNN)", "`game.load_level`", None),
    ]


def write_header(path, crafts, songs, tabs, sources, catalog):
    L = []
    w = L.append
    w("// GENERATED by tools/gen_constants.py: do not edit by hand, run the script again instead.")
    w(f"// From: {', '.join(sources)} and the script's own lists.")
    w("// Named constants for engine code and (through lua_constants.cpp) the read-only Lua tables. Mods: API/CONSTANTS.md.")
    w("#pragma once")
    w("")
    w("namespace r2const {")
    w("")
    w("struct Named {")
    w("    const char* name;   // the constant's name (playable_crafts.XWING -> \"XWING\")")
    w("    long long value;")
    w("    const char* label;  // what it is (a ? = a guess)")
    w("};")
    w("struct Table {")
    w("    const char* lua;    // the Lua table's name")
    w("    const char* alias;  // its other Lua name (nullptr none)")
    w("    const Named* rows;")
    w("    int count;")
    w("};")
    w("struct Song {")
    w("    const char* name;")
    w("    int song;           // MusyX song id: the constant's value (MusicPlay 0x7FD4CE78 r4)")
    w("    int group;          // its MusyX song group (MusicPlay r3)")
    w("    int cue;            // the music cue index (MusicSet? 0x7FD4D264, cue table 0x7FDDBBC8); -1 none")
    w("    const char* kind;   // mission, menu, cutscene, jingle, unknown")
    w("    const char* label;")
    w("};")
    w(f"// The game's sound table 0x7FDDBF30 (SoundTableInit? 7FD50A98): {SOUND_COUNT} entries of 12 bytes, ids 0-{SOUND_COUNT - 1}")
    w(f"inline constexpr int kSoundCount = {SOUND_COUNT};")
    w("struct SoundName {")
    w("    int id;               // sound id 0 - kSoundCount-1 (sfx.play)")
    w("    const char* category; // sounds.txt's category/sub (\"ui/select\")")
    w("    const char* label;")
    w("};")
    w("")
    for lua, alias, ns, rows, fmt, what, _, _ in tabs:
        if ns is None:
            continue
        w(f"// {lua}: {what}")
        w(f"namespace {ns} {{")
        for ident, name, label in rows:
            w(f"constexpr long long {name} = {fmt(ident) if not fmt(ident).endswith(')') else ident};  // {label}")
        w(f"inline constexpr Named kRows[] = {{")
        for ident, name, label in rows:
            w(f"    {{{cstr(name)}, {ident}, {cstr(label)}}},")
        w("};")
        w(f"}}  // namespace {ns}")
        w("")
    w("// The player craft states as PLAYERCRAFT_STATE_* (PLAYERCRAFT_STATE_LAND = 9)")
    for ident, name, label in CRAFT_STATES:
        w(f"constexpr int PLAYERCRAFT_STATE_{name} = {ident};")
    w("")
    w("// craft_swap.cpp's Lua names, by craft index")
    w("inline constexpr const char* kCraftLuaNames[] = {" + ", ".join(cstr(x[3]) for x in crafts) + "};")
    w("// Tech upgrade type -> its byte and bit in the owned-upgrade table 0x80095E40 (pilot save +0x4B)")
    w("struct UpgradeBit {")
    w("    int byte, bit;")
    w("};")
    w("inline constexpr UpgradeBit kTechUpgradeBits[] = {" + ", ".join(f"{{{b}, {bit}}}" for _, _, _, b, bit in TECH_UPGRADES) + "};")
    w("")
    w("// Every named sound effect, as sounds.txt has it (the SOUND BROWSER's SOUND list: ui.pick kind \"sound\")")
    w("inline constexpr SoundName kSoundNames[] = {")
    for ident, cat, label in catalog:
        w(f"    {{{ident}, {cstr(cat)}, {cstr(label)}}},")
    w("};")
    w("")
    w("inline constexpr Song kSongs[] = {")
    for song, group, cue, kind, label, name in songs:
        w(f"    {{{cstr(name)}, {song}, {group}, {cue}, {cstr(kind)}, {cstr(label)}}},")
    w("};")
    w("namespace music {")
    for song, group, cue, kind, label, name in songs:
        w(f"constexpr int {name} = {song};  // group {group}: {label}")
    w("}  // namespace music")
    w("")
    w("// The song's entry, or nullptr when no known song has that id.")
    w("inline const Song* findSong(int song) {")
    w("    for (const Song& s : kSongs)")
    w("        if (s.song == song) return &s;")
    w("    return nullptr;")
    w("}")
    w("")
    w("// Every named table but music (lua_constants.cpp makes one Lua table of each)")
    w("inline constexpr Table kTables[] = {")
    for lua, alias, ns, rows, fmt, what, _, _ in tabs:
        if ns is None:
            continue
        w(f"    {{{cstr(lua)}, {cstr(alias) if alias else 'nullptr'}, {ns}::kRows, int(sizeof {ns}::kRows / sizeof(Named))}},")
    w("};")
    w("")
    w("}  // namespace r2const")
    w("")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(L))


def write_doc(path, songs, tabs, sources):
    L = []
    w = L.append
    w("# Red Two constants")
    w("")
    w("Names for the game's numbers, so a mod never needs a raw id (as `#define` names in C):")
    w("")
    w("```lua")
    w("music.play(music.BATTLE_OF_YAVIN_1)             -- not group 70, song 11")
    w("game.load_level(levels.BATTLE_OF_HOTH)          -- not 3")
    w("sfx.play(sound.MENU_BACK)                       -- not 0x1E2")
    w("if game.state() == game_state.PAUSED then ... end")
    w("if menu.current() == menu_state.OPTIONS then ... end")
    w("local ship = enemy_capital.STAR_DESTROYER        -- 0x28")
    w("```")
    w("")
    w("They are read-only tables every mod can see (writing to one is an error). Engine code has the same")
    w("names in `src/runtime/game_constants.h` (`r2const::enemy_ships::TIE_FIGHTER`, `r2const::PLAYERCRAFT_STATE_LAND`).")
    w("Each table also has `name(value)` (the constant's name, or nil) and `label(value)` (what it is):")
    w("`objects.name(0x77)` is `\"XWING\"`.")
    w("")
    w(f"Generated by `tools\\gen_constants.py` from {', '.join(f'`{s}`' for s in sources)} and its own")
    w("lists. Do not edit this file: change the name files or the script and run it again. A label with a ?")
    w("is a guess.")
    w("")
    w("| Table | Also called | Its numbers | Taken by |")
    w("|---|---|---|---|")
    for lua, alias, ns, rows, fmt, what, taken, _ in tabs:
        w(f"| [`{lua}`](#{lua.replace('_', '_')}) | {f'`{alias}`' if alias else ''} | {what} | {taken} |")
    w("")
    for lua, alias, ns, rows, fmt, what, taken, note in tabs:
        w(f"## {lua}")
        w("")
        if lua == "music":
            w("`music.play(song [, volume])` plays it in the front-end menus (volume 0-127, default 116, as the main")
            w("menu). `music.group(song)` gives its MusyX group, `music.cue(song)` its cue index (what level scripts")
            w("use) and `music.kind(song)` mission / menu / cutscene / jingle / unknown.")
            w("")
            w("| Name | Song | Group | Cue | Kind | Title |")
            w("|---|---|---|---|---|---|")
            for song, group, cue, kind, label, name in songs:
                w(f"| `music.{name}` | {song} | {group} | {cue if cue >= 0 else ''} | {kind} | {label} |")
            w("")
            continue
        if note:
            w(note)
            w("")
        w("| Name | Value | What |")
        w("|---|---|---|")
        for ident, name, label in rows:
            w(f"| `{lua}.{name}` | {fmt(ident)} | {label} |")
        w("")
    with open(path, "w", encoding="utf-8", newline="\n") as f:
        f.write("\n".join(L))


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--names", default=os.path.join(root, "debug", "names.txt"))
    ap.add_argument("--sounds", default=os.path.join(root, "debug", "sounds.txt"))
    ap.add_argument("--header", default=os.path.join(root, "src", "runtime", "game_constants.h"))
    ap.add_argument("--doc", default=os.path.join(root, "API", "CONSTANTS.md"))
    a = ap.parse_args()

    crafts = CRAFTS
    objects = build_objects(a.names)
    songs_raw, sfx_raw, catalog = read_sounds(a.sounds)
    sfx_named = unique([(i, l) for i, l in sfx_raw], "sfx")
    fixed_names = {n for _, n, _ in SFX_FIXED}
    sfx = list(SFX_FIXED) + [(i, n if n not in fixed_names else n + "_2", l) for i, n, l in sfx_named]
    sfx.sort(key=lambda r: (r[0], r[1] not in fixed_names))
    music = unique([(s[0], s[4]) for s in songs_raw], "music")
    songs = [s + (n,) for s, (_, n, _) in zip(songs_raw, music)]
    tabs = tables(crafts, objects, sfx, LEVELS)
    sources = ["debug/names.txt", "debug/sounds.txt"]

    os.makedirs(os.path.dirname(a.header), exist_ok=True)
    os.makedirs(os.path.dirname(a.doc), exist_ok=True)
    write_header(a.header, crafts, songs, tabs, sources, catalog)
    write_doc(a.doc, songs, tabs, sources)
    print(", ".join(f"{len(t[3]) if t[3] is not None else len(songs)} {t[0]}" for t in tabs))
    print(f"wrote {a.header}")
    print(f"wrote {a.doc}")


if __name__ == "__main__":
    main()
