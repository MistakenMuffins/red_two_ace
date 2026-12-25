# What Lua mods can do today, and what is missing

State of the Lua API (API 2) on 2026-12-21, Lua only: what a mod can do with no engine change. Details of each
call are in [LUA-API.md](LUA-API.md); how to write a mod is in [MODDING-GUIDE.md](MODDING-GUIDE.md).

Many calls in LUA-API.md are still marked untested or unbuilt. "Possible" below means the API exists, not that
every call in it has been tried in game.

## Possible now

### Menus and screens
- Add rows to the game's own front-end screens, replace a screen, or build new screens in the game's style
  (`menu.extend`, `menu.screen`, `menu.replace`); a row on the EXTRAS page (`extras.add`).
- A 3D ship on a menu screen (`menu.ship`), holograms and wireframes (`world.set_look`).
- Passcodes of your own (`menu.passcode`).
- Rows and pages on the in-mission pause menu, the pause emblem and its texts (`pause.*`).
- Languages: your own text files per language (`tr`, `lang.*`).

### On screen in a mission
- The game's own centre text and counter line (`hud.announce`, `hud.counter`), short messages (`hud.toast`).
- Boxes of text and icons beside the HUD (`hud.panel`), health bars over objects (`hud.world_bar`).
- Windows of buttons, text fields and sliders (`ui.window`), toolbars, pickers.
- Hide the radar, HUD in cockpit only (`hud.set_radar`, `hud.set_cockpit_only`), the wingman d-pad prompt.
- Subtitles for voice lines (`voice_start` / `voice_end` events), your own fonts for other alphabets.

### Input
- Keys and controller combinations players can rebind in Controls > MOD INPUTS (`input.bind`).
- Held keys, buttons, sticks, mouse and wheel (`input.held`, `input.stick`, ...).

### The player and the mission
- Health, lives, ammo, laser power, ion charge, team, speed, state (`player.*`).
- Swap the player's craft mid-mission, swap the wingmen's crafts (`player.swap_craft`, `player.swap_wingmen`).
- Craft variants: another model on a base craft with its own stats file; player skins (`player.skin`).
- Hold-B charged shots, ion stun.
- Slow motion, holding the game, fades, pausing (`game.set_speed`, `game.set_hold`, `game.set_fade`, `game.set_pause`).
- Mission stats, medal requirements and progress, failing a mission, timers (`mission.*`).
- The original missions' script parts and flags (`mission.get_part`, `mission.get_flag`, `mission.set_flag`).
- Wingmen: orders, defend, tuning, more than two wingmen (`wingmen.*`).
- Events for hits, deaths, kills, weapon fire, crashes, pickups, trigger zones, craft swaps, save states.

### The world
- Spawn any object class the game can make, in any level (models brought from other levels), flight groups,
  fog clouds, pickups (`world.spawn`).
- Damage, health, speed, position, rotation, scale, power, teams, destroying and removing objects (`world.*`).
- AI: the game's own attack orders, targets, evasion, or steering an AI craft from Lua (`ai.*`); built-in brains.
- Drive an AT-ST / AT-PT with no AI (`control.*`); AT-AT falls and explosions.
- Turrets, guns and weapons fired from Lua (`weapon.*`), custom weapon models, homing missiles, sonic mines.
- Spline paths objects and the camera ride (`path.*`), flight groups of placed objects (`group.*`).
- Trigger zones (`trigger.*`), endless spawners, ambient flybys, action scripts (blow up, ion shock, barrage,
  weather presets, superlaser...) through the shared `core.*` libraries.
- Shields (Maw style), big bolts, beams, blasts, line tests, the superlaser, hyperspace exit, space debris,
  scorch marks, distant battle fire, the game's own fire and smoke emitters.
- Lights, ship lights, glow masks, fog and the sky (sky boxes, sky objects), terrain looks.
- Custom models (`.glb`) as scenery, as weapon models, or worn by real game objects (custom entity models).
- The game's numbers: every class's stats and weapon files, from files a mod ships (`<mod>\objects\<id>.json`)
  or from Lua (`stats.*`).

### Camera and cutscenes
- Take the game's camera, free camera, camera shots, field of view kicks (`camera.*`).
- Play the game's cutscenes or a custom level's own cutscenes of scenes, with puppets, events and
  hi-detail ships (`cutscene.*`).

### Sound and music
- Any of the game's 522 sounds (`sfx.play`), any song (`music.play`), voice lines (`voice.play`).
- A mod's own `.wav` sounds named in its weapon and effect files (`objects\sounds\<name>.wav`).

### Custom missions
- Share one mission as its own `.r2mod`: `level.export` (the level editor's LEVEL > EXPORT).
- Missions packs: custom missions with their own terrain, sky, objects, paths, triggers, objectives, medals,
  waves, sequences, cutscenes and a `mission.lua` script; challenge maps; play modes on the mission select.

### Data and settings
- Saved data per mod and per pilot (`data.*`), JSON files in the mod's own folder (`data.read_file`).
- Settings players change in the launcher, declared in `mod.json` (`settings.*`).
- The game's save (unlocks, medals, upgrades), read only (`profile.*`); the game's and Red Two's options.

### Other games
- Rebel Strike models and sounds from the player's own disc (`rs.*`), Rogue Squadron 3D crafts from the
  player's install (`rs1.*`), Rogue Leader's own ships as low-poly scenery (`rl:` names).

## Missing for more in-depth mods

Ordered by how much they would open up. Each would be a generic API any mod could use.

| # | What | Today | What it would take |
|---|---|---|---|
| 1 | **Play a mod's own sound from Lua** | `.wav` files only play through weapon and effect files | `sfx.play_file(name [, volume [, x, y, z]])` on the engine's custom sound player (`csound::play` exists) |
| 2 | **A mod's own music** | Only the game's songs | Streaming an `.ogg` / `.wav` as the music track, with the game's music volume |
| 3 | **Texture replacements in a mod** | Only the global `textures\` folder; a `.r2mod` cannot carry a texture pack | A mod's `textures\` folder loaded as a pack while the mod is on |
| 4 | **Mods talking to each other** | Each mod is sealed off | `events.emit(name, ...)` for custom events, or a shared table a mod publishes |
| 5 | **Dependencies enforced** | `dependencies` is only shown | Load a mod after the mods it needs; switch it off (with a reason) when one is missing; check `game_version` too |
| 6 | **Drawing on the HUD** | Text and a fixed set of icons | Images (`.png` from the mod) and simple shapes (lines, rectangles, circles) in HUD units |
| 7 | **A new playable craft** | Variants and skins reuse a base craft's cockpit, HUD and sounds | A craft entry of its own on the hangar and mission select, its own cockpit model and HUD layout |
| 8 | **Making missions in the public build** | The Mission Creator is only in the developer build | Ship the level editor (or a player version of it) in the release |
| 9 | **Reading a mod's own text files** | JSON (`data.read_file`) and Lua (`require`) only | `data.read_text(name)` for `.txt` / `.csv` in the mod's folder |

Not planned (out of a Lua mod's reach on purpose): files outside the mod's own data, programs and libraries,
network access, writing the game's memory card save, changing the original missions' own scripts.

## Before a release

- **LUA-API.md** is the developer's working reference: 138 "untested" and 130 "unbuilt" notes, thread names,
  `C:\RedTwo` paths and ModdedAPI mentions. It needs a public pass (or a public copy) that drops those notes and
  marks only what is still experimental.
- **mod_defaults.json** says `game_version` 1.4; it should be the release's version.
- Calls still marked untested should be tried in game, or listed as experimental.
