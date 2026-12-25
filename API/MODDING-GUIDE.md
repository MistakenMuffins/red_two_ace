# Writing Lua mods for Red Two

A guide to making your first mod and finding your way around the API. For every function in detail, see
[LUA-API.md](LUA-API.md) (the reference) and [CONSTANTS.md](CONSTANTS.md) (named ids for crafts, levels,
sounds, music and objects). A working example sits in `examples\crazy_tie`.

## Contents

1. [What a mod is](#1-what-a-mod-is)
2. [Your first mod in five minutes](#2-your-first-mod-in-five-minutes)
3. [mod.json](#3-modjson)
4. [How a mod runs](#4-how-a-mod-runs)
5. [The sandbox and its limits](#5-the-sandbox-and-its-limits)
6. [Common jobs](#6-common-jobs)
7. [Finding mistakes](#7-finding-mistakes)
8. [Sharing a mod: .r2mod packages](#8-sharing-a-mod-r2mod-packages)
9. [Custom missions](#9-custom-missions)
10. [Good habits](#10-good-habits)
11. [Where to look next](#11-where-to-look-next)

## 1. What a mod is

A mod is a folder that holds Lua scripts and data. Red Two runs those scripts in a safe sandbox while you
play. With them a mod can change menus, add HUD texts and windows, react to what happens in a mission,
spawn ships, change the game's numbers, play sounds and music, and make whole custom missions.

Mods are **Lua only**. A mod cannot ship programs or libraries (`.exe`, `.dll`), read or write files outside
its own data, or touch the game's memory. That is why a mod from someone else is safe to install.

Mods live in either of these folders:

| Folder | Use |
|---|---|
| `mods\` next to `red_two.exe` | mods you install or write |
| `user\mods\` (the user folder, where `settings.ini` is) | the same, kept apart from the program |

Each mod is a folder inside one of them (`mods\hello_world\`), or one `.r2mod` file dropped in that
installs itself (see [section 8](#8-sharing-a-mod-r2mod-packages)).

## 2. Your first mod in five minutes

1. Make the folder `mods\hello_world\` next to `red_two.exe`.
2. Put a `mod.json` in it:

   ```json
   {
     "name": "Hello World",
     "id": "hello_world",
     "version": "0.1.0",
     "author": "Your name",
     "description": "Says hello when a mission starts."
   }
   ```

3. Put a `mod.lua` beside it:

   ```lua
   log("Hello World loaded")

   events.on("mission_start", function(level)
       hud.announce{ text = "HELLO, ROGUE LEADER", secs = 3 }
   end)
   ```

4. Start the game (or press **RELOAD MODS** on the MODS page if it is already running) and fly any mission.
   The greeting shows in the middle of the screen in the game's own gold font.

The MODS page lists your mod with its name, version and description. Its check box turns it on and off.

`examples\crazy_tie` is a real one, still small: in every mission one TIE fighter flies at twice the speed and
attacks you, pass after pass, and another comes when you shoot it down. Its speed and the wait before the next
one are in its **Mod settings**. Read its `mod.lua` alongside this guide; it is about 60 lines.

## 3. mod.json

`mod.json` describes the mod. Every field is optional, but give at least `name`, `id`, `version` and
`description`.

| Field | What it is |
|---|---|
| `name` | The name players see |
| `id` | Letters, digits, `_` and `-`. Becomes the folder name when installed from a package |
| `version` | `MAJOR.MINOR.PATCH`. Start at `0.1.0`; PATCH for a fix, MINOR for a feature, MAJOR when saves or mods that rely on yours would break |
| `author` | Your name (or a list of names) |
| `description` | One or two lines for the MODS page |
| `api_version` | The Lua API you wrote it for. This Red Two has API **2**; a mod asking for an older one is not loaded |
| `dependencies` | Ids of mods yours needs (shown on the MODS page) |
| `needs` | Other games your mod uses: `"rebel_strike"`, `"rs1"` (see LUA-API.md, "Other games' files") |
| `settings` | Options players change in the launcher (see [Settings](#settings-players-can-change)) |
| `type` | `"missions"` for a missions pack (see [section 9](#9-custom-missions)) |
| anything else | `website`, `license`, ...: shown on the MODS page as `key: value` |

A `thumbnail.png` beside it (512 x 288 is a good size) is shown on the MODS page.

The main script is `mod.lua`, or a file named after the folder (`hello_world.lua`).

## 4. How a mod runs

**Loading.** At launch, Red Two loads every mod that is switched on, in folder-name order. The code at the
top of `mod.lua` runs once, then. That is where a mod sets things up: it registers event handlers, key
bindings, menu rows and timers. Folders whose name starts with `_` are skipped.

**Events.** Most of a mod's work happens in functions the game calls back:

```lua
events.on("mission_start", function(level) ... end)   -- the player's craft appears
events.on("mission_end", function() ... end)           -- the mission (or its part) ended
events.on("player_hit", function(...) ... end)         -- see LUA-API.md "Player and mission data"
events.on("menu.enter", function(screen, lua_screen) ... end)
```

LUA-API.md, section "events", lists them all.

**Every frame and timers.** For code that runs over time:

```lua
events.on("update", function(dt, real_dt) ... end)    -- every frame; dt = game seconds this frame
timer.after(3, function() ... end)                     -- once, 3 seconds from now
local id = timer.every(1, function() ... end)          -- every second, until timer.cancel(id)
```

A timer made in a mission runs on game time (it slows and pauses with the game) and is dropped when the
mission ends, unless made with `{ keep = true }`.

**Reloading.** **RELOAD MODS** on the MODS page reloads every mod from disk at the next menu screen. Edit
`mod.lua`, reload, try again: no restart needed.

**Each mod has its own globals.** Two mods never overwrite each other's variables. Still, prefer `local`
for everything.

## 5. The sandbox and its limits

Mods get Lua 5.4's `string`, `table`, `math`, `utf8` and `coroutine` libraries, `os.clock`, `os.time`,
`os.date`, `os.difftime`, and Red Two's tables (`events`, `hud`, `world`, `player`, ...).

They do not get `io`, `os.execute`, `os.remove`, `package`, `debug`, `dofile`, `loadfile`, `string.dump` or
bytecode loading. To keep data, use [`data`](#saving-data).

| Limit | Value | What happens past it |
|---|---|---|
| Memory, all mods together | 64 MiB | the allocation fails |
| One call (an event, a timer, a button) | 0.25 s and 20 million instructions | the mod is stopped and switched off |
| Loading a mod's file | 2 s | the same |
| Frame time | over 4 ms a frame for 3 s in a row | the mod is switched off (a warning from 1 ms) |

A frame at 60 fps is 16.7 ms for the whole game: aim for well under 1 ms. A mod that errors or runs too long is
switched off and the others keep running; the MODS page says why.

## 6. Common jobs

Short recipes. Each names the LUA-API.md section with the details.

### Text on screen

```lua
hud.announce{ text = "WAVE 1", secs = 2 }   -- the game's big centre text (in a mission)
hud.counter("TARGETS LEFT: 5")              -- the game's counter line, until hud.close_counter()
hud.toast("SHIELDS DOWN")                   -- a short message
```

For a box of your own beside the HUD, `hud.panel(name, def)`. See "Mission texts (announcer)" and
"HUD panels".

### A key or button

```lua
input.bind("my_mod_boost", { key = "Keypad 5", pad = "back + dpdown", label = "Boost" }, function()
    -- runs when pressed, in a mission
end)
```

The player can change it in **Controls > MOD INPUTS**. Names must be unique across mods, so start them
with your mod's id. Avoid Back alone and Back + RB / LB / X / Y / A / B / d-pad left, right, up: those are
Red Two's own. See "input.bind".

### A window of buttons

```lua
ui.window("my_menu", {
    title = "PICK ONE",
    items = {
        { text = "X-WING", on_select = function() player.swap_craft("xwing") end },
        { text = "CANCEL", cancel = true },
    },
})
```

It takes the controller, keyboard and mouse while it is open and hides when the game hides its HUD. See
"ui.window".

### Rows in the menus

```lua
pause.add({ text = "MY MOD", page = "my_mod_page" })       -- a row on the pause menu (up to 4, all mods together)
extras.add(...)                                            -- a row on the EXTRAS page
menu.extend("main", { text = "MY SCREEN", ... })           -- a row on a front-end screen
```

See "Pause menu" and "menu".

### Saving data

```lua
local best = data.get("best_time", 0)
data.set("best_time", 42.5)
data.pilot.set("unlocked", true)          -- kept per pilot (save slot)
```

Values are numbers, strings, booleans and tables of those. Each mod sees only its own file
(`user\modsave\mods\<mod>.json`). The game's own save is read only (`profile`). See "data".

### Settings players can change

Declare them in `mod.json`; they appear in the launcher under MODS > your mod > **Mod settings**:

```json
"settings": [
  { "key": "greeting", "label": "Greeting", "type": "text", "default": "HELLO" },
  { "key": "loud", "label": "Loud", "type": "bool", "default": false },
  { "key": "range", "label": "Range", "type": "number", "min": 500, "max": 5000, "step": 250, "default": 2500 }
]
```

```lua
local range = settings.get("range")
events.on("config_changed", function(key, value, old) ... end)
```

See "Mod settings".

### Sounds and music

```lua
sfx.play(sound.XWING_SFOILS_OPENED)   -- named ids in CONSTANTS.md
music.play(music.DOGFIGHT_ACTION)
voice.play(1880)               -- a voice line ("Next wave incoming!")
```

See "sfx", "music", "Voice lines and subtitles".

### Ships and objects

```lua
world.spawn {
    class = enemy_ships.TIE_FIGHTER,      -- named ids in CONSTANTS.md
    distance = 600,                       -- ahead of your craft (or x, y, z)
    act = true,                           -- the game runs it as in a mission (else it waits for Lua)
    done = function(h, why)               -- a few frames later
        if not h then return log("no TIE: " .. why) end
        world.set_health(h, 50)
        ai.attack(h, "player")            -- the game's own attack order
    end,
}
```

Spawning works in any level, also where the level has no model for that class (it is brought over from
another level on the disc). See "Spawning objects", "AI brains" and "Player and mission data".

### The game's numbers

Every object class has a JSON file of numbers (speed, health, guns, ...). A mod changes them by shipping
`objects\<id>.json` with only the fields it changes, or from Lua:

```lua
stats.set("playercraft_xwing", "MaxSpeed", 300)   -- the X-wing's is 197.4
```

See "Object stats" (field names in `objects\_original\`).

## 7. Finding mistakes

- **lua.log.** Every `print`, `log` and error goes to `debug\lua.log` (in a release: `user\debug\lua.log`),
  with the mod's name. Read it first when something does not happen.
- **The MODS page** shows each mod as ON, OFF or ERROR, with the error.
- **Errors stop a mod**, not the game: fix it, then RELOAD MODS.
- Wrap work that may fail in `pcall` when your mod should carry on regardless.

## 8. Sharing a mod: .r2mod packages

A `.r2mod` is one file holding a whole mod (a zip renamed). Players drop it in their `mods\` folder and the
game installs it within two seconds (on the MODS page) or at the next start.

**Making one:**

```
python tools\pack_r2mod.py mods\hello_world
```

or drag the mod folder onto `tools\pack_r2mod.bat`. The package goes to `build\r2mod\<id>-<version>.r2mod`.
Drag a `.r2mod` onto it to check one without installing it.

**What may be in it:** only `.lua .json .png .glb .txt .md .wav`, the level files `.s8 .r2t .movie`, and
`README`, `LICENSE`, `CHANGELOG`, `CREDITS`. Anything else and the whole package is refused. Limits: 64 MiB a
file, 1 MiB a script, 4096 files, 512 MiB in all. Files and folders starting with `_` or `.` are left out.

**Never ship other games' files.** Models and sounds taken from Rebel Strike, Rogue Squadron 3D or the Rogue
Leader disc are made on each player's own PC: your mod names them (`"rs:<name>"`, `"rl:<model>"`) and says
`"needs"` in its `mod.json`. The packer refuses such files.

Installing a newer package of the same mod replaces the old one; the player's on/off choice, settings and
saved data stay.

## 9. Custom missions

A **missions pack** is a mod whose `mod.json` has `"type": "missions"`. Each folder in its `levels\` is a
mission (`levels\<name>\level.json` and its files). Its missions show in the Custom Missions room, not on
the MODS page, and it is always on.

```json
{ "name": "Ison Missions", "id": "ison_missions", "type": "missions", "version": "1.0.0",
  "description": "Three missions over Ison." }
```

A mission can have its own script, `levels\<name>\scripts\mission.lua`, returning a function that runs when
the mission starts. The scripting calls for missions (objectives, waves, trigger zones, paths, cutscenes,
weather, ...) are in LUA-API.md from "Custom levels and the sky" on.

One mission alone: `level.export(id)` from Lua, or `python tools\pack_r2mod.py --mission mods\my_missions\levels\<name>`
from the source tree, packs it as a missions pack of its own. To share several, pack the
whole missions pack like any mod (section 8).

## 10. Good habits

- Start every global name you register (bindings, windows, panels, pause pages) with your mod's id.
- Keep `update` handlers short; use timers for things that happen now and then.
- Check `player.craft()` (or `game.state()`) before doing mission things from a menu-time callback.
- After a save state loads (`events.on("state_loaded")`), look up the objects you kept handles to again.
- Write menu text in capitals: the game's font has no lower case.
- Put debug keys and texts behind `game.is_developer()`.
- Raise `version` each time you share a new package.

## 11. Where to look next

- [LUA-API.md](LUA-API.md): every function, event and table, by subject.
- [CONSTANTS.md](CONSTANTS.md): named ids (`playable_crafts.*`, `enemy_ships.*`, `objects.*`, `music.*`, `sound.*`, `levels.*`).
- `examples\crazy_tie`: the sample mod.
- [MODDING-STATUS.md](MODDING-STATUS.md): what mods can do today, and what is not possible yet.
