# Red Two Lua API

Everything a mod (or a `menus\*.lua` file) can call. It is kept up to date as functions are added.
The code behind it is `src/runtime/lua_core.cpp` (loading, the sandbox) and
`src/runtime/lua_menu.cpp` (menus, sounds, music, events, game), `src/runtime/lua_profile.cpp` (profile, options, storage), `src/runtime/lua_cheats.cpp` (cheats), `src/runtime/lua_play.cpp` (in a mission:
the player's craft, holding the game, windows, key bindings), `src/runtime/lua_pause.cpp` (the pause menu), `src/runtime/lua_camera.cpp` (the camera API and the free camera), `src/runtime/custom_level.cpp` (custom levels, the sky, the player's position)
and `src/runtime/lua_constants.cpp`
(the named constants, generated into `game_constants.h`).

Last updated: 2026-12-12 (API 2.5: one `weapon.fire` for turrets, controlled and spawned objects; `world.set_weapons_on` replaced `weapon.set_ai_fire`. API 2.0: get_/set_ names, one name per job, walker.* gone; see API 2.0 renames).

## Contents

- [API 2.0 renames](#api-20-renames): the old names and their new ones (2026-12-11)
- [Mods: where they go and how they load](#mods-where-they-go-and-how-they-load)
- [.r2mod packages and mod_defaults.json](#r2mod-packages-and-mod_defaultsjson): one-file mods, the project's default metadata (author 3DTwinkie), `tools\pack_r2mod.bat`, `tools\new_mod.bat`
- [Keys](#keys)
- [What Lua can and cannot do](#what-lua-can-and-cannot-do)
- [Positions, layouts and text](#positions-layouts-and-text)
- [menu](#menu): `menu.extend`, `menu.screen`, `menu.replace`, `menu.open`, `menu.back`, `menu.go`, `menu.refresh`, `menu.current`, `menu.is_multiplayer`, `menu.lua_screen`, `menu.cursor`, `menu.passcode`, `menu.SCREEN`, [`menu.ship`](#a-3d-ship-in-the-menus-menuship), and [the EXTRAS page](#the-extras-page-extras): `extras.add`, `extras.remove`, `extras.list`, `extras.open`
- [multiplayer](#multiplayer) (online co-op: host, join, the open games; for the game's own menus)
- [Items](#items) (the rows of a screen)
- [Boards](#boards) (rows of texts in columns, a page at a time: Rogue Leaders)
- [Where the player is (nav)](#where-the-player-is-nav): `nav.current`, `nav.debug`, the stages and the way back
- [Languages (lang)](#languages-lang): `lang.get`, `lang.code`, `lang.set`, `lang.list`, `text\<code>.lua`
- [sfx](#sfx): `sfx.play`, `sfx.get_name`, `sfx.set_name`, `events.on("sfx")` (every sound the game plays), the `sound_namer` mod
- [music](#music): `music.play`, `music.group`, `music.cue`
- [game](#game): `level.load`, `game.leaders`, `game.text`, `game.state`, `game.is_developer`, `game.save_settings`, `settings.get_game`, `settings.set_game`, `game.volume`
- [In a mission](#in-a-mission): `player.craft`, `player.can_swap`, `player.swap_craft`, `player.swap_wingmen`, `player.swapping`, `player.land`, `player.take_off`, `crafts.list`, `game.set_hold`, `game.get_speed`, `game.set_pause`, `game.get_pause`, `game.set_fade`, `game.get_fade`, `game.get_hud`, `input.bind`, `input.held`, `input.get_key`, `input.mouse_held`, `input.pad_held`, `input.key_held`, `input.stick`, `input.wheel`, `ui.window`, `ui.close`, `ui.is_open`, `ui.toolbar`, `ui.close_toolbar`, `ui.is_toolbar_open`, `ui.reset_position`, `ui.is_clean_view`, `ui.set_clean_view`
- [Camera](#camera): `camera.editor`, `camera.get_toggle_key`, `camera.view`, `camera.set_view`, `camera.shots`, `camera.add_shot`, `camera.set_shot`, `camera.remove_shot`, `camera.active_shot`, `camera.look_through`, `camera.free_cam`, `camera.get_smoothing`, `camera.set_pause_world`, `camera.get_freeze_player`, `camera.get_hide_player`, `camera.set_selected`, `camera.get_selected`, `camera.lock`, `camera.locked`, `camera.top_view`, `camera.get_grid`, `camera.grid_point`, `camera.clicks`, `camera.marks`, `camera.pick_at`, `camera.picked`, `camera.pointer_ray`, `camera.get_selection`, `camera.set_selection`, `camera.take_edits`, `camera.set_transform`, `camera.is_grabbing`, `camera.set_boxes`, `camera.map_center`, `camera.frame`, `camera.map_bounds`, `camera.free`, `camera.release`, `camera.owner`, `camera.get`, `camera.release_blend`, `camera.held_kind`
- [Cutscenes](#cutscenes): `cutscene.play`, `cutscene.play_scene`, `cutscene.stop`, `cutscene.playing`, `cutscene.current`, `cutscene.time`, `cutscene.at`, `cutscene.entrance`, `cutscene.list`, `cutscene.get`, `cutscene.new`, `cutscene.set`, `cutscene.remove`, `cutscene.edit`, `cutscene.add_scene`, `cutscene.set_scene`, `cutscene.remove_scene`, `cutscene.puppet`, `cutscene.puppets`, `cutscene.trim`, `cutscene.record_flight`, `cutscene.stop_recording`, `cutscene.is_recording`, `cutscene.undo_take`, `cutscene.trim_take`, `cutscene.set_take`, `cutscene.take`, `cutscene.set_key`, `cutscene.remove_key`, `cutscene.keys`, `cutscene.set_keys_mode`, `cutscene.copy_keys`, `cutscene.events`, `cutscene.add_event`, `cutscene.set_event`, `cutscene.remove_event`, `cutscene.mission_time`, `cutscene.mission_cues`, `cutscene.add_mission_event`, `cutscene.remove_mission_event`, `cutscene.wave_destroyed`, `cutscene.challenge_wave`, events `cutscene_start`, `scene_start`, `scene_end`, `cutscene_end`, `send_wave`, `challenge_wave_start`, `challenge_wave_end`, `world.set_puppet` (puppets; a custom level's own cutscenes of scenes, one file per cutscene), `cutscene.set_hi_detail`, `cutscene.get_hi_detail`, `cutscene.set_hi_detail_fit`, `cutscene.set_hi_detail_map`, `cutscene.get_hi_detail_info`, `cutscene.set_hi_detail_crew`, `cutscene.get_hi_detail_crew`, `cutscene.set_hi_detail_pilots`, `cutscene.get_hi_detail_pilots`
- [Custom levels and the sky](#custom-levels-and-the-sky): `level.list`, `level.load`, `level.current`, `level.loading`, `level.exit`, `level.win`, `level.lose`, `player.position`, `player.set_position`, `sky.list`, `sky.set`, `sky.reset`, `sky.get`, `sky.shown`, [sky objects](#sky-objects) (`sky.add_object`, `set_object`, `remove_object`, `clear_objects`, `get_objects`, `get_view`, `get_pictures`), [challenge maps](#challenge-maps)
- [Terrain](#terrain): `terrain.get_mode`, `terrain.set_mode`, `terrain.info`, `terrain.dump`, `terrain.get_look`, `terrain.set_look`, `terrain.heightmap_png`, `terrain.painted`, `terrain.set_outer`, `terrain.get_outer`, `terrain.reload_textures`, `terrain.textures_folder`, `terrain.texture_layers`, `terrain.texture_painted` (our own ground in custom levels)
- [Spawning objects](#spawning-objects): `world.spawn`, `world.despawn`, `world.set_held`, `world.set_asleep`, `world.pin`, `weapon.fire`, `weapon.launch`, `weapon.shoot`, `world.pose`, `world.turn`, `world.scale`, `world.facing`, `world.destroy`, `world.delete`, `world.get_destroy_mode`, `world.set_position`, `world.set_puppet`, `world.get_puppet`, `world.set_power`, `world.get_power`, `weapon.guns`, `weapon.types`, `weapon.set_gun`, `world.spawned`, `world.spawnable`, `world.spawn_classes`, `world.asset_packs`, and [turrets](#turrets): `world.turrets`, `world.turret`, `weapon.fire`, `world.get_team`, and [pickups](#pickups): `world.pickups`, `world.pickup`, `events.on("pickup")`
- [Custom entity models](#custom-entity-models-host--skin): `world.spawn{entity}`, `world.set_skin`, `world.get_skin`, `world.set_skin_part`, `world.get_skin_part`, `world.get_skin_nodes`, the model json's `Entity` block (a custom .glb worn by a real game object: a turret that turns and shoots)
- [Hangar bay](#hangar-bay): `hangarbay.open`, `hangarbay.close`, `hangarbay.is_open`, `hangarbay.info`, `hangarbay.camera`, `hangarbay.clicks` (a copied hangar as its own screen: the Ship Editor's)
- [Ship nodes](#ship-nodes): `nodes.list`, `nodes.find`, `nodes.world`, `nodes.save`, `nodes.reload`, `nodes.folder`, `nodes.hull_target`, `nodes.pick`, `nodes.hull_box`, `nodes.get_part`, `nodes.to_part`, `nodes.to_world` (the Ship Editor, EXTRAS > SHIP EDITOR)
- [Model looks](#model-looks): `world.set_look`, `world.get_look`, `menu.ship` `look` (wireframe holograms)
- [Engine control](#engine-control): `control.take`, `control.release`, `control.input`, `control.walk_to`, `control.look_at`, `control.set_head`, `weapon.fire`, `control.state`, `control.head`, `control.controlled`, `control.camera` (the engine moves an AT-ST or AT-PT, no AI, no jerk; for the editor and cutscenes)
- [AI brains](#ai-brains): `ai.control`, `ai.release`, `ai.steer_to`, `ai.speed`, `weapon.auto`, `world.set_weapons_on`, `ai.evade`, `ai.state`, `ai.controlled`, `ai.attack`, `ai.clear_attack`, `ai.set_patrol_point`, `ai.target`, `ai.remove_target`, `ai.find_target`, `ai.targets`, [brains](#ai-brains-built-in): `ai.use`, `ai.define`, `ai.brain`, `ai.brains` (Lua decides where an AI craft flies; the game's steering flies it; custom missions only)
- [Spline paths](#spline-paths): `path.new`, `path.record`, `path.stop_recording`, `path.is_recording`, `path.last_recorded`, `path.add`, `path.set_point`, `path.remove_point`, `path.points`, `path.clear`, `path.delete`, `path.list`, `path.group`, `path.get_view`, `path.closed`, `path.show`, `path.length`, `path.at`, `path.follow`, `path.stop`, `path.set_speed`, `path.followers`, `path.get_edit`, `path.get_drop`, `path.get_drop_height`, `path.get_selected`, `path.set_selected`, `path.get_picked`, `path.get_hovered`, `path.add_mid`, `path.grab`, `path.rename`, `path.attach`, `path.attach_speed`, `path.attached`, `path.set_action`, `path.actions` (a curve through points; objects and the camera ride it; mouse editing)
- [Trigger zones](#trigger-zones): `trigger.add`, `trigger.set`, `trigger.get`, `trigger.list`, `trigger.remove`, `trigger.rename`, `trigger.show`, `trigger.show_only`, `trigger.get_edit`, `trigger.set_selected`, `trigger.get_selected`, `trigger.get_picked`, `trigger.script`, `trigger.scripts`, event `"trigger"` (boxes that start scripted events when the player or watched objects go in)
- [Action scripts](#action-scripts-coreactions): `require("core.actions")`: `actions.run`, `actions.settle`, `actions.stop`, `actions.stop_all`, `actions.running`, `actions.list` (blow_up, ion_shock, dive_on_fire, rock, barrage, superlaser, target_fire, weather and its presets, destroy and its parts, destroy_objects; cutscene ACTION events run them); `require("core.weather")`: `weather.set`, `weather.encode`, `weather.decode` (rain / snow, none to heavy); `require("core.destroy")`: `destroy.run`, `destroy.run_object`, `destroy.encode`, `destroy.decode` (placed objects or their parts: a Star Destroyer's shield domes)
- [Endless spawners](#endless-spawners-corespawner): `require("core.spawner")`: `spawner.create`, `spawner.set`, `spawner.start`, `spawner.stop`, `spawner.remove`, `spawner.clear`, `spawner.info`, `spawner.list`, `spawner.groups` (Rebel Strike's endless TIEs: groups that keep coming and go after the player, removed when far away)
- [Flight groups of placed objects](#flight-groups-of-placed-objects): `group.add`, `group.set`, `group.get`, `group.list`, `group.remove`, `group.tag`, `group.untag`, `group.release`, `group.of`, `group.set_selected`, `group.get_selected`, `group.get_picked`, `group.show` (placed units tagged to an empty controller that moves, turns and rides a path; members follow strict or loose)
- [Laser bolt ends](#laser-bolt-ends): `events.on("bolt_end")`, `fx.effect`, the `LaserEnd` stats, the `bolt_puffs` mod (a small explosion where bolts run out of range), `fx.bolt_glow` + the `laser_glow` mod (bolts glow brighter), `fx.explosion_looks` + the `ship_explosions` mod (random explosion pictures), `fx.emitter`, `fx.emitter_stop`, `fx.emitters` (the game's own fire and smoke), `placed.add_emitter`, `placed.set_emitter`, `placed.remove_emitter`, `placed.list_emitters`, `placed.get_selected_emitter`, `placed.set_selected_emitter`, `placed.show_emitters`, `fx.emitter_effects` (placed emitters, saved with a custom level)
- [Placed custom models](#placed-custom-models-the-level-editors-custom-models): `placed.add_model`, `placed.set_model`, `placed.remove_model`, `placed.list_models`, `placed.get_selected_model`, `placed.set_selected_model`, `placed.show_models`, `placed.model_files`, `placed.model_info` (your own .glb models as scenery, saved with a custom level), [`rl.import`, `rl.has`](#rogue-leaders-own-ships-as-low-poly-decoration-rl-names) (the game's Star Destroyer, Home One and Mon Cal cruiser, low poly)
- [Distant battle fire](#distant-battle-fire): `fx.get_distant_fire`, `fx.set_distant_fire`, `fx.reset_distant_fire`, `fx.distant_shot`, `events.on("distant_fire")` (the far-off laser fire and explosions of Endor, the Death Star surface, Bespin and Razor Rendezvous)
- [Scorch marks on ships](#scorch-marks-on-ships-fxscorch): `fx.scorch`, `fx.scorch_clear`, `fx.scorches`, `fx.scorch_settings`, event `object_shot`, the `scorch_marks` mod (black burn marks that ride the ship, until the level ends)
- [Player and mission data](#player-and-mission-data): `world.damage`, `world.set_invulnerable`, `world.set_min_health`, `world.get_min_health`, `world.get_health`, `world.set_health`, `world.get_max_health`, `world.get_speed`, `world.get_velocity`, `world.set_speed_scale`, `world.get_speed_scale`, `world.set_weapons_on`, `world.is_weapons_on`, `world.get_ion`, `world.set_ion`, `world.set_stunned`, `world.is_stunned`, events `object_hit`, `weapon_fire`, `player.get_health`, `player.set_health`, `player.get_lives`, `player.set_lives`, `player.get_team`, `player.set_team`, `player.get_state`, `player.get_speed`, `player.get_boost`, `player.is_wings_closed`, `player.is_guns_on`, `player.get_ammo`, `player.set_ammo`, `player.get_laser_power`, `player.set_laser_power`, `player.get_ion_charge`, `player.set_ion_charge`, [`player.set_charged_shot`](#hold-b-charged-shot-playerset_charged_shot-charge-events), `player.get_charged_shot`, events `charge_start`, `charge`, `charge_release`, [`player.set_ion_stun`](#player-ion-stun-playerset_ion_stun-get_ion-set_stunned-player_ion), `player.get_ion_stun`, `player.get_ion`, `player.set_ion`, `player.set_stunned`, `player.is_stunned`, `player.get_handle`, event `player_ion`, [events `player_collide`, `object_crash`](#crashes-and-collisions-player_collide-object_crash), [`mission.get_part`](#original-mission-script-parts-and-flags), `mission.get_flag`, `mission.set_flag`, `mission.get_flags`, events `mission_part`, `mission_flag`, `player.is_cockpit`, [`player.skin`](#player-skins-and-rs1-crafts), `player.is_skinned`, `rs1.import`, `rs1.crafts`, [`games.available`](#other-games-files-game-paths-and-needs), `games.list`, `rs.available`, `rs.files`, `rs.exists`, `rs.import`, `rs.models`, `rs.sounds`, `mission.stats`, `mission.get_medal_requirements`, `mission.get_medal_progress`, `mission.fail`, `mission.default_craft`, `mission.timers`, `wingmen.list`, gameplay events
- [Wingman orders and picking](#wingman-orders-and-picking): `world.pick`, `world.info`, `wingmen.attack`, `wingmen.form_up`, `wingmen.target`, `hud.lock`, `hud.unlock`, `hud.lock_state`, `hud.prompt`, `hud.close_prompt`, `hud.is_prompt_open`, `sfx.play`, `sfx.stop`, `voice.play_order`, `wingmen.defend`, `wingmen.defending`, `wingmen.status`, `wingmen.set_tuning`, `wingmen.get_tuning`, `wingmen.set_page`, `wingmen.get_page`, `wingmen.set_order_voices`, `wingmen.get_order_voices`
- [HUD panels](#hud-panels): `hud.panel`, `hud.close_panel`, `hud.is_panel_open`, `hud.world_bar`, `hud.close_world_bar`, `hud.get_radar`, `hud.get_cockpit_only`, `hud.toast`, `game.is_hud_shown`, `game.cutscene` (a mod's own box of text and icons on the flight HUD)
- [Glow masks](#glow-masks): `glow.set`, `glow.get`, `glow.reset`, `glow.list`: self-lit spots on textures (`_glow.png` masks)
- [Lights](#lights): `light.add`, `light.set`, `light.remove`, `light.clear`, `light.get`, `light.list`: your own lights in custom levels
- [Ship lights](#ship-lights): `light.add` with `glow` / `blink` / `beam` / `spot` / `ground`, `light.set_on`, `light.is_on`, `light.set_game_lights`, `light.get_game_lights`, `light.set_game_on`, `light.is_game_on`, `light.set_game_aim`, `light.get_game_aim`, `light.set_model_lights`, `light.get_model_lights`, `light.set_level_lights`, `light.is_level_lights`, `fx.set_object_fx`, `fx.get_object_fx` (the game's own model lights on any object, cone lights, the game's own lights as real lights, the Academy searchlights)
- [AT-ATs](#at-ats): `world.atat_fall`, `world.atat_explode`, `world.get_atat_state`, `events.on("atat_fell")`, `events.on("atat_down")`, the AT-AT class file keys
- [Shields (placeable Maw-style shields)](#shields-placeable-maw-style-shields): `world.add_shield`, `world.set_shield`, `world.remove_shield`, `world.shield_hit`, `world.get_shield`, `world.shields` (see-through dome / wall shields, hex or RS1 style, SOLID, the level editor's SET AS SHIELD)
- [Big bolts and blasts](#big-bolts-and-blasts): `fx.bolt`, `fx.bolt_stop`, `fx.superlaser`, `fx.superlaser_stop`, `fx.blast`, `fx.beam`, `fx.beam_set`, `fx.beam_stop`, `fx.beams`, `world.raycast`, `env.cloud_flash` (big laser bolts from the sky or a capital ship, area damage, beams Lua drives, a line test, cloud flashes), the `orbital_bombardment` and `bwing_focus_cannon` mods
- [Hyperspace exit](#hyperspace-exit): `fx.hyperspace_exit`, `fx.hyperspace_stop`, `fx.get_hyperspace_state`, `camera.fov_kick` (dropping out of hyperspace: the tunnel, star streaks, zoom blur, flash, arriving from far away), the `hyperspace_exit` mod
- [Capital ship crashes](#capital-ship-crashes): the `capital_crash` mod (pure Lua since API 2.5) and the calls it uses: `world.set_keep_on_death`, `world.get_rotation`, `world.set_rotation`, `world.set_velocity`, `terrain.get_height`, `world.explode`, `world.remove`
- [Space debris](#space-debris): `debris.set`, `debris.get`, `debris.count`, `debris.clear` (TIE wreckage stays in space battles), the `space_debris` mod
- [Voice lines and subtitles](#voice-lines-and-subtitles): `events.on("voice_start")`, `events.on("voice_end")`, `voice.playing`, `voice.play`, `voice.kind`, the `subtitles` mod, the subtitle editor and languages
- [Every frame and timers](#every-frame-and-timers): `events.on("update")`, `timer.after`, `timer.every`, `timer.cancel`, `timer.time`, `timer.game_time`, `timer.frame_ms`, the frame-time budget
- [Pause menu](#pause-menu): `pause.add`, `pause.page`, `pause.open`, `pause.close`, `pause.remove`, `pause.is_open`, `pause.shown`, `pause.set_emblem`, `pause.get_emblem`, `pause.set_text`, `pause.get_text`
- [profile](#profile): `profile.pilot`, `profile.unlocked`, `profile.unlocks`, `profile.upgrade`, `profile.medal`, `profile.craft_codes`, `profile.flags` (the game's save, read only)
- [settings: engine options](#settings-engine-options): `settings.get_engine`, `settings.set_engine`, `settings.list_engine` (Red Two's own options, such as auto aim)
- [data: a mod's saved data](#data-a-mods-saved-data): `data.get`, `data.set`, `data.remove`, `data.keys`, `data.clear`, `data.save`, `data.pilot.*` (a mod's own saved data)
- [events](#events): `events.on`
- [cheats](#cheats): `cheats.set`, `cheats.get`, `cheats.toggle`, `cheats.run`, `cheats.list`, `cheats.info`, `cheats.reset`, `cheats.summary` (checked cheats: speed, damage, free cam, ...)
- [Object stats](#object-stats): `stats.list`, `stats.get`, `stats.default`, `stats.original`, `stats.folder`, `stats.set_map`, `stats.get_map_edits` (the per-object JSON files: ship speeds, weapons, ...)
- [Helpers](#helpers): `print`, `log`, `require`, `load`, `mod.name`, `mod.id`, `mod.version`, `mod.author`, ...
- [Constants](#constants): `playable_crafts`, `playercraft_state`, `game_state`, `menu_state`, `tech_upgrades`, `music`, `sound`, `friendly_ships`, `friendly_capital`, `enemy_ships`, `enemy_capital`, `secondary_weapon`, `objects`, `levels`
- [Numbers](#numbers): screens, levels, sounds

---

## API 2.0 renames

API 2.0 (2026-12-11: "keep the set/get") cleaned up the names. There are no old names left (no wrappers):
a mod that calls one gets the usual "attempt to call a nil value" error. Rules:

- A property is read with `get_x` and changed with `set_x`; a yes/no question is `is_x`.
- One job, one name: weapons and firing are `weapon.*`, effects (bolts, blasts, emitters) `fx.*`, placed editor
  emitters and models `placed.*`, settings `settings.*`, a mod's own saved data `data.*`, sounds `sfx.*`, voice lines
  `voice.*`, levels `level.load`.
- `walker.*` is gone: use `control.*` ([Engine control](#engine-control)).
- mod.json `api_version`: `mods\mod_defaults.json` says `"2"`. A mod that sets `"api_version": "1"` (or lower) is
  refused at load with a message naming this section (`mods\_retired` keeps API 1 mods; they are not loaded).
- The menu calls (`menu.*`, `pause.*`, `extras.*`, `missions.leave`) are unchanged for now: they move to `ui.page`
  with the menu overhaul.

Tools: `tools\api2_migrate.py tools\api2_renames.txt <folder>` renames old names in a folder of .lua/.md/.cpp files;
`tools\api2_check.py <ModdedAPI folder> tools\api2_renames.txt` lists every old or unknown `ns.name` call in Lua.

| Old (API 1) | New (API 2) |
|---|---|
| `world.fire` | `weapon.fire` |
| `world.turret_fire` | `weapon.fire` (API 2.5) |
| `world.shoot` | `weapon.shoot` |
| `world.launch` | `weapon.launch` |
| `world.guns` | `weapon.guns` |
| `world.gun_types` | `weapon.types` |
| `world.set_gun` | `weapon.set_gun` |
| `world.sonic_mine` | `weapon.sonic_mine` |
| `world.bolt` | `fx.bolt` |
| `world.bolt_stop` | `fx.bolt_stop` |
| `world.blast` | `fx.blast` |
| `world.effect` | `fx.effect` |
| `world.emitter` | `fx.emitter` |
| `world.emitter_stop` | `fx.emitter_stop` |
| `world.emitters` | `fx.emitters` |
| `world.emitter_effects` | `fx.emitter_effects` |
| `world.bolt_glow` | `fx.bolt_glow` |
| `world.place_emitter` | `placed.add_emitter` |
| `world.set_placed_emitter` | `placed.set_emitter` |
| `world.remove_placed_emitter` | `placed.remove_emitter` |
| `world.placed_emitters` | `placed.list_emitters` |
| `world.placed_emitter_selected` | `placed.get_selected_emitter` |
| `world.select_placed_emitter` | `placed.set_selected_emitter` |
| `world.show_placed_emitters` | `placed.show_emitters` |
| `world.place_model` | `placed.add_model` |
| `world.set_placed_model` | `placed.set_model` |
| `world.remove_placed_model` | `placed.remove_model` |
| `world.placed_models` | `placed.list_models` |
| `world.placed_model_selected` | `placed.get_selected_model` |
| `world.select_placed_model` | `placed.set_selected_model` |
| `world.show_placed_models` | `placed.show_models` |
| `world.model_files` | `placed.model_files` |
| `world.model_info` | `placed.model_info` |
| `world.freeze` | `world.set_asleep` |
| `world.hold` | `world.set_held` |
| `world.puppet` | `world.set_puppet` |
| `world.is_puppet` | `world.get_puppet` |
| `world.power` | `world.set_power` |
| `world.powered` | `world.get_power` |
| `world.team` | `world.get_team` / `world.set_team` |
| `world.destroy_mode` | `world.get_destroy_mode` / `world.set_destroy_mode` |
| `world.scene_playing` | `editor.is_scene_playing` |
| `ai.fire` | `weapon.auto` |
| `ai.game_fire` | `world.set_weapons_on` (API 2.5) |
| `weapon.fire_turret(t, n)` (2.0) | `weapon.fire(t, n)` (API 2.5) |
| `control.fire(h, n)` | `weapon.fire(h, n)` (API 2.5) |
| `weapon.set_ai_fire(h, on)` (2.0) | `world.set_weapons_on(h, on)` (API 2.5; it stays off until turned on, dies, the mission ends or Lua reloads) |
| `crash.set`, `crash.get`, `crash.list`, `crash.now` | gone (API 2.5): `mods\capital_crash` is pure Lua, see [Capital ship crashes](#capital-ship-crashes) |
| `game.hold` | `game.set_hold` |
| `game.holding` | `game.get_hold` |
| `game.pause` | `game.set_pause` |
| `game.paused` | `game.get_pause` |
| `game.fade` | `game.set_fade` |
| `game.faded` | `game.get_fade` |
| `game.hud` | `game.get_hud` / `game.set_hud` |
| `game.hud_shown` | `game.is_hud_shown` |
| `game.speed` | `game.get_speed` / `game.set_speed` |
| `game.option` | `settings.get_game` |
| `game.set_option` | `settings.set_game` |
| `game.load_level` | `level.load` |
| `missions.launch` | `level.load` |
| `missions.play` | `missions.start` |
| `camera.freeze_player` | `camera.get_freeze_player` / `camera.set_freeze_player` |
| `camera.hide_player` | `camera.get_hide_player` / `camera.set_hide_player` |
| `camera.game_keys` | `camera.get_game_keys` / `camera.set_game_keys` |
| `camera.toggle_key` | `camera.get_toggle_key` / `camera.set_toggle_key` |
| `camera.smoothing` | `camera.get_smoothing` / `camera.set_smoothing` |
| `camera.grid` | `camera.get_grid` / `camera.set_grid` |
| `camera.pause_world` | `camera.set_pause_world` |
| `camera.select` | `camera.set_selected` |
| `camera.selected` | `camera.get_selected` |
| `path.select` | `path.set_selected` |
| `path.selected` | `path.get_selected` |
| `path.picked` | `path.get_picked` |
| `path.drop_height` | `path.get_drop_height` / `path.set_drop_height` |
| `path.drop` | `path.get_drop` / `path.set_drop` |
| `path.view` | `path.get_view` / `path.set_view` |
| `path.edit` | `path.get_edit` / `path.set_edit` |
| `trigger.select` | `trigger.set_selected` |
| `trigger.selected` | `trigger.get_selected` |
| `trigger.picked` | `trigger.get_picked` |
| `trigger.edit` | `trigger.get_edit` / `trigger.set_edit` |
| `group.select` | `group.set_selected` |
| `group.selected` | `group.get_selected` |
| `group.picked` | `group.get_picked` |
| `terrain.mode` | `terrain.get_mode` |
| `terrain.look` | `terrain.get_look` |
| `env.fog` | `env.get_fog` |
| `env.light` | `env.get_light` |
| `env.horizon` | `env.get_horizon` |
| `env.heat_shimmer` | `env.get_heat_shimmer` |
| `env.sun_position` | `env.get_sun_position` |
| `env.weather` | `env.get_weather` |
| `env.fog_banks` | `env.get_fog_banks` |
| `env.clouds` | `env.get_clouds` |
| `env.trails` | `env.get_trails` |
| `env.space` | `env.get_space` |
| `env.flat` | `env.get_flat` |
| `env.sky_tint` | `env.get_sky_tint` |
| `env.volume` | `env.get_volume` |
| `level.view_distance` | `level.get_view_distance` |
| `level.debris_field` | `level.get_debris_field` |
| `level.debris_ground` | `level.get_debris_ground` |
| `level.bounds` | `level.get_bounds` |
| `level.editor_data` | `level.get_editor_data` |
| `level.objective` | `level.get_objective` |
| `level.ground` | `level.get_ground` |
| `level.return_to` | removed |
| `level.set_return` | removed |
| `hud.radar` | `hud.get_radar` / `hud.set_radar` |
| `hud.cockpit_only` | `hud.get_cockpit_only` / `hud.set_cockpit_only` |
| `hud.panel_open` | `hud.is_panel_open` |
| `hud.prompt_open` | `hud.is_prompt_open` |
| `hud.sound` | `sfx.play` |
| `hud.stop_sounds` | `sfx.stop` |
| `hud.voice` | `voice.play_order` |
| `ui.pick_open` | `ui.is_pick_open` |
| `ui.toolbar_open` | `ui.is_toolbar_open` |
| `config.get` | `settings.get` |
| `config.set` | `settings.set` |
| `config.all` | `settings.all` |
| `config.reset` | `settings.reset` |
| `config.list` | `settings.list` |
| `options.get` | `settings.get_engine` |
| `options.set` | `settings.set_engine` |
| `options.list` | `settings.list_engine` |
| `modfile.read` | `data.read_file` |
| `modfile.write` | `data.write_file` |
| `wingmen.formation` | `wingmen.get_formation` / `wingmen.set_formation` |
| `wingmen.offset` | `wingmen.get_offset` |
| `wingmen.tune` | `wingmen.set_tuning` |
| `wingmen.tuning` | `wingmen.get_tuning` |
| `glow.bloom` | `glow.get_bloom` / `glow.set_bloom` |
| `sky.current` | `sky.get` |
| `walker.*` | removed: use `control.*` |
| `storage.*` | `data.*` |
| `storage.pilot.*` | `data.pilot.*` |
| `player.health` | `player.get_health` (and new `player.set_health`) |
| `player.lives` | `player.get_lives` |
| `player.state` | `player.get_state` |
| `player.speed` | `player.get_speed` |
| `player.boost` | `player.get_boost` |
| `player.wings` | `player.is_wings_closed` |
| `player.guns_on` | `player.is_guns_on` |
| `player.ammo` | `player.get_ammo` (and new `player.set_ammo`) |
| `player.cockpit` | `player.is_cockpit` |
| `player.skinned` | `player.is_skinned` |
| `light.aim_game` (ModdedAPI, Ship Lights) | `light.set_game_aim` (ported into api 2026-12-16) |
| `light.game_aim_info` (ModdedAPI) | `light.get_game_aim` |
| `light.model_lights` (ModdedAPI) | `light.get_model_lights` |
| `fx.object_fx` (ModdedAPI) | `fx.get_object_fx` |
| `placed.model_settings` (ModdedAPI, model settings files) | `placed.get_model_settings` (ported into api 2026-12-16) |
| `placed.model_health` (ModdedAPI) | `placed.get_model_health` |


## Mods: where they go and how they load

A mod is a folder with a `mod.lua` in it (or a Lua file named after the folder, such as
`debug_level\debug_level.lua`). Mods are read from two places, in folder-name order:

1. `<red_two.exe's folder>\mods\` (in a dev build: `build\windows\mods\`)
2. `<user folder>\mods\` (next to `settings.ini`)

The game's own screens done in Lua live in `<red_two.exe's folder>\menus\`. They load before the
mods: `main.lua` (the main menu), `options.lua` (Options), `game_settings.lua` and
`sound_settings.lua`.

- A folder or file whose name starts with `_` is skipped. That is how you turn one off:
  `_ship_test`, `_main.lua`.
- A mod that errors, or runs too long, is turned off and the others keep running. The error goes
  to `debug\lua.log`.
- When a `menus\` file is off or broken, the game's own screen is used instead.

### Built-in tools: the leveleditor folder

`<red_two.exe's folder>\leveleditor\` (in a dev build: `build\windows\leveleditor\`; else `<user folder>\leveleditor\`)
holds the built-in tools (2026-12-03): the Custom Missions room, the level scripts and the shared libraries
(`_lib`, `require("core.<name>")`). The build copies the source tree's `leveleditor\` there,
only the files that are missing, so the copies next to red_two.exe are the ones the game runs and you edit.

| Folder | What it is |
|---|---|
| `custom_levels` | CUSTOM MISSIONS on the main menu (the Custom Missions room) and the blank test level |
| `scripts` | Scripts the custom levels' objects follow (2026-12-05). `default_ai.lua` is the **default AI controller** every placed object gets in a play test (PLAY SCENE / FLY): a flight group with no path of its own circles on its spot (it rides a hidden closed loop, path group `"ai"`, not drawn, listed or meant to be saved; centred on its spawn point, radius 200, at its cruise speed: ~12 s a lap at 105; 🟡 2026-12-05 14:19 UTC: "looking good" at 250, 200 chosen), its fighters follow and break off to fight enemies that come near; walkers (AT-AT, AT-ST, AT-PT) stand still (`world.pin`, turning allowed, AI guns hold fire); anything on an editor path keeps it; anything tagged to a flight group controller (`group.of`) gets nothing (the
group flies it, 2026-12-08); everything else keeps the game's own AI. Stop / STOP SCENE removes the loops. Numbers at the top of the file (Ctrl+R). Added 2026-12-05, untested |


Each folder loads like a mod (same sandbox, `mod.json`, `require`, `levels\`; `mod.core` is `true`), after the
`menus\` files and before the mods, but always: it is never switched off and is not on the MODS pages. A folder in
`mods\` with the same name is skipped (and left off the MODS list), so an old copy never loads twice: debug\lua.log
says so. Level ids stay the same (`"custom_levels/creator"`, `"my_missions/<name>"`). The saved missions are not a
built-in tool any more: they are the missions pack `mods\my_missions` (2026-12-16, [Missions packs](#missions-packs-custom-missions-in-mods)).

### Switching mods on and off, mod.json and thumbnail.png

The launcher's **MODS** tab starts with **MODS INSTALLED**: every mod the loader would load, on
the left with a check box, and the selected mod's details on the right. Enter / A (or a click on
the box) switches a mod on or off.

- The ones switched off are listed in `<user folder>\mods_disabled.txt`, one folder name per
  line (`#` starts a comment; it can be edited by hand). A mod not in it is on, so a new mod
  starts on. The loader skips the listed ones and writes `mod <name> is switched off` to
  `debug\lua.log`.
- A change applies when the mods next load: at launch, with Ctrl+R in the menus, or with the
  **RELOAD MODS** row of the in-game MODS page (it reloads at the next front-end menu screen).
- The `_` prefix still works and hides the folder from the list altogether.
- The right panel reads, without running any Lua, the mod folder's `mod.json` (the manifest of
  the `.r2mod` plan) and `thumbnail.png` (PNG, shown at 16:9 up to the panel's width; 512x288
  is a good size). Without `mod.json` the panel shows the folder's name, and the `--` comment
  lines at the top of `mod.lua` as the description.
- It also shows how the mod is doing this run: ON - running, OFF, ERROR (with the error), or
  that it loads at the next reload. `ON*` / `OFF*` in the list mean a reload is still needed.

```json
{
  "name": "Ship Swap",
  "id": "ship_swap",
  "version": "1.0.0",
  "description": "Tab opens a panel to swap to another craft in the middle of a mission.",
  "dependencies": []
}
```

Every field is optional. `author` (also read as `maker` or `authors`) may be a list,
`dependencies` a list of mod ids (shown, not yet enforced). Any other text field (`website`,
`license`, ...) is shown in the panel as `key: value`. Fields left out come from
`mod_defaults.json` (next section): the panel says which ones (`From mod_defaults.json: author,
game_version, api_version`).

### Other games' files: Game paths and "needs"

Added 2026-12-09 (thread "Link a Rebel Strike disc path for mods"), 🟡 not built yet. Code:
`src/runtime/game_paths.cpp` (paths, checks, the Rebel Strike disc's file table), the launcher page in
`gfx/menu.cpp` (`pagePaths`), the load check in `lua_core.cpp` (`missingGames`).

The player chooses their other Star Wars games once, in the launcher's **GAME > Game paths** page; every mod
and importer that uses those games' assets reads them from there (no mod asks for its own path):

| id | Game | What is chosen | settings.ini |
|---|---|---|---|
| `rebel_strike` | Rogue Squadron III: Rebel Strike | the player's own GameCube disc image, USA (GLRE64): .iso, .gcm, .rvz or .wia | `rs_disc_path` |
| `rs1` | Rogue Squadron 3D (PC, 1998) | the install folder (or its `ROGUE` / `ROGUE\DATA\OUT`, where DATA.HDR / DATA.DAT are) | `rs1_folder` |

A mod says which it uses in `mod.json`:

```json
{ "name": "Rebel Strike crafts", "id": "rs_crafts", "needs": ["rebel_strike"] }
```

A mod whose game is not set (or not usable) is not loaded: the MODS list shows `NEEDS GAME` and the panel
`ON - waiting: needs your Rebel Strike disc: set it in GAME > Game paths (then RELOAD MODS)`. Nothing from these
games ever goes in a mod or a `.r2mod`: what is made from them is made on the player's PC
(`<user folder>\imported\<game>\`). Mods never see the paths themselves.

| Function | What it does |
|---|---|
| `games.available(id)` | `true`, or `false, why` (`"rebel_strike"` or `"rs1"`) |
| `games.list()` | `{ { id = "rebel_strike", title = "Rebel Strike", available = true, what = "..." }, ... }` |
| `rs.available()` | The Rebel Strike disc is set and usable: `true`, or `false, why` |
| `rs.files([prefix])` | The disc's file names (`"Rogue3/data.dat"`, ...), only those starting with `prefix` (any case) when given; `nil, why` without a disc |
| `rs.exists(name)` | `true` when the disc has that file (`/` or `\`, any case) |
| `rs.import(name)` | Makes a Rebel Strike model (`"SFXSonicMine"`, `"Xwing_wm"`: its `_ge` resource without the suffix) or sound event (`"player_jsf_sonic_mine_xplo"`) from the disc into `<user folder>\imported\rebel_strike\` (once; kept until the disc image changes) and registers it: `"rs:<name>"` then works as a model (`world.model`, weapon `Model`, `player.skin`) or sound file name (effect sound `File`). `"rs:<name>", "model"` / `"sound"`, or `nil, why`. `"png@<texture>"` (2026-12-09, the lock arrows) makes a HUD texture as a PNG in `textures\` and returns `"rs:png@<texture>", "texture"` (nothing registers it). Object and effect files that name `"rs:<name>"` need no call (made when the files are read); call it for names set from Lua. The first model outside data.dat's static set builds an index (~1-2 s, once) |
| `rs.models()` | Every model name on the disc (`{ "Awing_wm", ... }`, ~1900), or `nil, why` |
| `rs.sounds()` | Every sound event name (`{ "atst_explo", ... }`, 1011), or `nil, why` |
| `rs1.import()` | See [Player skins and RS1 crafts](#player-skins-and-rs1-crafts): reads the `rs1` folder chosen here |

C++ (`game_paths.h`): `gamepaths::available`, `path`, `rs1DataDir`, and `rsFiles` / `rsRead` / `rsReadPart` read
any file of the Rebel Strike disc straight from the image (ISO or RVZ), for the importers to come. The Rebel Strike
importer (`rs_import.h`, 2026-12-09, 🟡 not built yet) reads only through them; nothing it makes may be put in a mod
(pack_r2mod refuses its .glb files): a mod names `"rs:<name>"` and says `"needs": ["rebel_strike"]`.

## .r2mod packages and mod_defaults.json

### mod_defaults.json: the project's default metadata

`mods\mod_defaults.json` (and its copy `build\windows\mods\mod_defaults.json`, the one the game
reads) holds the fields every mod made here shares:

```json
{
  "_about": "...",
  "_version_scheme": "MAJOR.MINOR.PATCH ...",
  "author": "3DTwinkie",
  "version": "0.1.0",
  "game_version": "1.4",
  "api_version": "1"
}
```

- Any field a mod's own `mod.json` leaves out is taken from it, so a mod's `mod.json` only needs
  `name`, `id`, `version`, `description` and `dependencies`. Change `author` there and every mod
  shows the new name. `name`, `id`, `description` and `dependencies` are never taken from it;
  keys starting with `_` are comments. Any other key you add (`website`, `license`) applies to
  every mod too.
- The game reads the file in the mod's own mods folder first, then the other mods folder. It is
  read again when it changes. The session log says which fields each mod took
  (`mod cheats: from mod defaults (api_version, author, game_version): ...`), and `debug\lua.log`
  has `mod cheats: 1.0.0 by 3DTwinkie, from its folder (api_version, author, game_version from mod_defaults.json)`.
- Mods installed from a `.r2mod` never use it: a package carries its own complete `mod.json`
  (the packer writes the defaults into it), so someone else's mod is never shown as 3DTwinkie's.

**Version scheme:** `MAJOR.MINOR.PATCH`. A new mod starts at `0.1.0`. PATCH for a fix, MINOR for a
new feature, MAJOR when saves or other mods relying on it would break. `1.0.0` once it has been
confirmed in game. Each mod keeps its own `version` in its `mod.json`.

### What a .r2mod is

One file that holds a whole mod: a zip (stored or deflate; no encryption, no zip64) renamed
`<id>-<version>.r2mod`. Inside, at its top (or inside one top folder, which is taken off):

| Path | |
|---|---|
| `mod.json` | Required. The manifest. `id` becomes the folder name (else the file name without its version: `cheats-1.0.0.r2mod` is `cheats`). |
| `mod.lua` (or `<id>.lua`) | Required. The main script. |
| `thumbnail.png` | The picture on the MODS page (512x288 is a good size). |
| `scripts\`, `levels\`, `assets\`, `text\` | As the mod wants. `require("scripts.ui")` loads `scripts\ui.lua`. Custom models go in `assets\` as `.glb` + `.png`. |

**The whitelist:** only `.lua .json .png .glb .txt .md` files, the data a missions pack's levels hold (`.s8 .r2t
.movie`, 2026-12-16), `.wav` sounds, and `README`, `LICENSE`,
`CHANGELOG`, `CREDITS` without an extension. Anything else (`.exe`, `.dll`, `.bat`, ...) and the
whole package is refused: mods are Lua only. Also refused: a path with `..`, a drive (`C:`) or a
leading `/`; a file or folder name starting with `.`; the same name twice; a file over 64 MiB; a
script over 1 MiB; more than 4096 files or 512 MiB unpacked; a file whose CRC does not match.

### Installing one

Drop the `.r2mod` in a mods folder (`build\windows\mods\` or `<user folder>\mods\`). The launcher's
MODS page (it looks every 2 seconds) or the next mod load (game start, Ctrl+R) installs it:

1. Every entry is checked (above), then unpacked to `mods\_r2mod_tmp\<id>\` with each CRC checked.
2. Only then it moves to `mods\<id>\`, with a `.r2mod-install.json` saying which package, when,
   and its files. The package goes to `mods\_packages\` (kept, to install again).
3. A refused package goes to `mods\_packages\failed\` with a `<file>.txt` next to it saying why.
   The MODS page lists the last packages under the mod list (green: installed, red: NOT
   INSTALLED and why).

- A newer (or older) package of a mod that was installed from a package replaces it. An older
  one is allowed but logged as `OLDER than the installed one`.
- A folder `mods\<id>` that was **not** installed from a package (a mod being written by hand,
  like `build\windows\mods\cheats`) is never overwritten: the package is refused and says so.
- Whether the mod is on or off (`mods_disabled.txt`) and its `storage` stay as they were.
- A file written in the last 2 seconds is left for the next look (it may still be copying).
- Everything is logged: the session log (tag `r2mod`) and `debug\r2mod.log` (every file with its
  size, method and CRC, the manifest, every decision).

### Making one: tools\pack_r2mod.bat

- Drag one or more mod folders onto `tools\pack_r2mod.bat` (no arguments: every mod in
  `build\windows\mods`). Each becomes `build\r2mod\<id>-<version>.r2mod`, with
  `mod_defaults.json` written into its `mod.json`. The mod's folder is not changed.
- Drag a `.r2mod` onto it to check it with the game's rules without installing.
- It stops on a file the game would refuse (`--skip-bad` leaves such files out instead). Folders
  and files starting with `_` or `.` are left out.
- Output and `debug\r2mod-pack.log` list every file and every field taken from the defaults.
- `python tools\pack_r2mod.py --help` for the options.

### Maps that ship their own mods

A custom level's folder can hold a `mods\` folder that works like the player's own one (2026-12-22, John's idea; 🟡 untested;
`mod_list.cpp` setMap / folders, `lua_core.cpp` startMap / endMap):

```
mods\my_missions\levels\<map>\
    level.json          "mods": ["ship_lights"]     mods wanted from the player's own mods folder (optional)
    mods\ship_lights\   mod.json, mod.lua, ...      a mod the map ships
```

- The map's mods load as the map loads and go when it is left: every script starts again both times (as Ctrl+R does), only
  for maps that ship mods. The player's other mods keep running beside them.
- **The same mod in both places: the map's copy runs in that map**, whichever is newer, also when the player switched
  theirs off. Everywhere else the player's own copy and choice count.
- A mod only named in `"mods"` is the player's copy. Switched off it stays off, not there it is missing: the Custom Missions
  list says so and the map plays without it.
- Settings: the map's copy uses the player's values for that mod, else its defaults. `storage`: the map's copy has its own.
- The map's mods are not on the MODS pages; the Custom Missions list shows them (`Includes: Ship Lights 0.7.0`).
- Off in online co-op. Same sandbox and file rules as any mod. Missions packs and maps inside a map's mod are ignored.
- A `.r2mod` dropped in the map's `mods\` is unpacked there when the map loads.
- A craft variant from the map's own mods can be its `player.craft`: it is looked up once they have run.
- **Level editor:** LEVEL > MODS sets each of your mods to NOT USED / PLAYER'S COPY / SHIP WITH MAP, with UPDATE when your
  copy is newer than the map's. Save the map once first. EXPORT packs the map's `mods\` and copies in the ones it only names.

In Lua: `mod.map`, `mod.level` ([Helpers](#helpers)), `level.get_mods`, `missions.on_room`.

### Starting a mod: tools\new_mod.bat

`tools\new_mod.bat` asks for an id and a name (or `python tools\new_mod.py my_mod "My Mod"`) and
makes `build\windows\mods\<id>\` and `mods\<id>\` with a `mod.json` (version from the defaults,
`0.1.0`) and a `mod.lua` that logs `<name> 0.1.0 by 3DTwinkie loaded`. It never overwrites a
folder.

### Missions packs: custom missions in mods\

A mod folder whose `mod.json` has `"type": "missions"` is a **missions pack** (2026-12-16, ported from ModdedAPI;
`mod_list.cpp`, `level_save.cpp`): its `levels\<name>\` folders are custom missions (id `"<folder>/<name>"`), shown only
in the game's Custom Missions menus (the Custom Missions room, LOAD MISSION). A pack is loaded like any mod (its `mod.lua`
runs the missions' `scripts\mission.lua`), but always: it is not on the MODS pages and `mods_disabled.txt` does not switch
it off. The Mission Creator saves into `mods\my_missions` (made from `leveleditor\_templates\my_missions` the first time a
mission is saved when it is missing; until 2026-12-16 the missions were in `leveleditor\my_missions`). A `.r2mod` of
missions is a pack: `mod.json` with `"type": "missions"`, the template's `mod.lua`, and `levels\`; dropped in `mods\` it
installs like any `.r2mod` and its missions show up. One mission alone: EXPORT at the bottom of the level editor's LEVEL panel (`level.export`), or `python tools\pack_r2mod.py --mission <its folder>`. A level's own files (`objects\`, `nodes\`, ...) are read from its
folder, also while it loads. Keep no `leveleditor\my_missions` beside it: a built-in folder of the same name hides the
`mods\` one (the loader skips a mod named like a built-in tool).

```json
{ "name": "Ison Missions", "id": "ison_missions", "type": "missions", "version": "1.0.0",
  "description": "Three missions over Ison.", "dependencies": [] }
```

## Keys

| Key | Where | What it does |
|---|---|---|
| A-Z, `!` (Shift+1), `?` (Shift+/) | Passcodes | Types the letter. The keyboard's game keys (W A S D, Space, Shift) stay off on this screen, so the letter grid doesn't move. Controllers work as usual. |
| Backspace | Passcodes | Deletes the last letter |
| Enter | Passcodes | Checks the code (as ENTER) |
| Esc | Passcodes | Back to Options |
| Ctrl+E | a mission | The free camera on / off, with the `freecam` mod on (Blender viewport keys; see [Camera](#camera)) |


`console.set(name, value)` (any mod, 2026-12-11): puts a variable into the Lua console's own globals (`true`, or `false`
for a bad name, and always `false` in the public build, which has no console). The `test_target` mod uses it: Left Ctrl + Left Shift + T sets `h` to the object your aim is on (else the
newest flight group / `world.spawn` object), and a small box in the top-right corner shows what `h` is now.

## What Lua can and cannot do

Mods run in a sandbox. They get the standard `string`, `table`, `math`, `utf8` and `coroutine`
libraries, `os.clock`, `os.time`, `os.date` and `os.difftime`, plus the tables on this page.

They do not get `io`, `os.execute`, `os.remove`, `package`, `debug`, `dofile`, `loadfile`,
`string.dump` or bytecode loading. A mod cannot touch files, programs or memory. The one way to
keep data is [data](#data-a-mods-saved-data), which checks every value and only reaches the mod's own file;
the game's save is read only ([profile](#profile)).

Limits:
- All of Lua together has 64 MiB of memory.
- One call (loading a mod or running one of its functions) can run 20 million instructions and
  0.25 s (2 s to load a mod's file). Past that the mod is stopped (a script stuck in a loop).
- A mod using over 4 ms a frame for 3 seconds in a row is turned off (see [Frame time](#frame-time)).
- Each mod has its own globals, so two mods never overwrite each other's variables.

## Positions, layouts and text

**Positions** are percentages of the menu's 4:3 screen, from its top-left corner: `x` 0–100 across,
`y` 0–100 down. The game's main menu has START at x 25, y 16.7, with rows 5.625 apart.

**Layouts** (the `layout` field of a screen):
- `"panel"` (the default) lays the screen out like the game's Special Features screen. The text
  sits on points ("nodes") of the 3D backdrop, so it unfolds when the screen opens and folds away
  when you leave, like the game's own screens. On a panel, `x` and `y` move the whole panel.
- `"free"` puts each row at `x`, `y` on the screen. That's the main menu's look, but free text
  does not fold with the backdrop. A screen that gives `x` or `y` without a `layout` is free.

**Text** can be a string or a function returning a string. A function is asked again each time
the screen is built, so call `menu.refresh()` to update it. The game's font has capital letters,
digits and some punctuation, so write menu text in capitals.

**Game text keys** (`key = "FrntEnd_opts_main_options"`) use the game's own text, in the game's
language, and its style. Give `text` as well to replace the words but keep the style. The keys are
the game's string names, such as `FrntEnd_StartScrn_start` or `FrntEnd_opts_main_passcodes`.

**Alignment** (`align = "left"`, `"right"` or `"center"`, on a screen or one item): with `"right"`,
`x` is the text's right edge and the row's spinning icon goes after the text.

---

## menu

### menu.extend(screen, item)

Adds an item to one of the game's screens, after its own items. For now only `"main"` works, plus
`"extras"`, which is the same as [`extras.add(item)`](#the-extras-page-extras).
The main menu takes up to 4 extra items when it is the game's own, and up to 9 rows in all when it
is the Lua one.

```lua
menu.extend("main", {
    text = "SHIP TEST",
    on_select = function() menu.open("ship_test") end,
})
```

`item` takes the fields under [Items](#items). `on_select` (or `go`) is required. `order` (a number, default 0; added
2026-12-22) places it among the added items: lower first, items with the same order as they were added. The main menu's
MULTIPLAYER has 1000, so it stays the last row. CUSTOM MISSIONS (leveleditor\custom_levels) shows only while a mod in
the mods folder has a level pack its room would list (`level.list()`: not `core`, not `listed = "hidden"`).

### The EXTRAS page (extras)

Added 2026-12-03 (the spec), 🟡 untested. Code: `menus\extras.lua` (the `extras` table itself is made by
`lua_menu.cpp`, so every built-in tool and mod sees it). EXTRAS is the main menu's third row (after START and OPTIONS),
shown only while it has an entry to list (2026-12-13): with no `extras.add` from a tool or mod (or every entry hidden by
its `visible` / `unlock`) the main menu has no EXTRAS row.
It opens a page in the Special Features look (rows on its 3D backdrop, BACK at the bottom; B or BACK goes back to the
main menu on EXTRAS). It lists HANGAR (`mods\hangar`) and every page a
mod adds. A screen holds 9 rows counting BACK: with more than 8 entries the page shows 7 and a **MORE** row that turns
to the next page (PAGE 1 OF 2 under the list).

A custom level started from an EXTRAS entry comes back to EXTRAS when it is left (pause QUIT, `level.exit()`, the award
screen's row): the engine remembers the menu page every level was opened from (see "Where the player is (nav)").

```lua
extras.add({
    id = "ship_editor",
    text = "SHIP EDITOR",
    description = "One ship in the hangar: look round it. Anchor points come next.",
    order = 40,
    on_select = function() level.load("ship_editor/stage") end,
})
```

| Function | What it does |
|---|---|
| `extras.add(entry)` | Adds an entry (or replaces the one with the same `id`). `true`, or `false` and why |
| `extras.remove(id)` | Takes an entry off. `true`, or `false` and why |
| `extras.list()` | The entries shown, in order: `{ id, text, description, order }` each |
| `extras.open()` | Opens the EXTRAS page (in the menus), on its first page |

An entry:

| Field | What it is | Default |
|---|---|---|
| `id` | Its name, unique on the page | `text` in lower case |
| `text` | The row's text (capitals; a string is made upper case), or a function returning it | needed (or `key`) |
| `key` | A game text key for the words instead of `text` | none |
| `on_select` | `function()` run when it is picked | needed (or `go`) |
| `go` | A screen to open instead: a `menu.screen` of the mod's own, or a game screen's name | none |
| `order` | Lower comes first; the same order goes by `id`. a SHIP EDITOR 20, HANGAR 30 | 100 |
| `description` | A line about it, kept for later (not shown yet) | none |
| `visible` | `function()`: left out while it returns `false` or `nil` | none |
| `unlock` | Only there once the game's save has this unlock (names under [profile](#profile)) | none |

A mod that is switched off in MODS never adds its entry. An error in an entry's `on_select` is written to
`debug\lua.log` with the entry's id; the page keeps working.

### menu.screen(name, def)

Makes a new screen of your own. Open it with `menu.open(name)`.

```lua
menu.screen("ship_test", {
    title = "SHIP TEST",
    items = {
        { text = "X-WING", on_select = function(row) print("picked row " .. row) end },
        { text = "OPTIONS", go = "options" },
    },
})
```

| Field | What it is | Default |
|---|---|---|
| `title` | The title, in gold. Text or function. | none |
| `title_key` | A game text key for the title (its words and style) | none |
| `title_node` | The backdrop node the title sits on | 3 on a panel |
| `title_x`, `title_y` | The title at a place of its own (percent) | 1.5 rows above the first (free) |
| `items` | The rows: a list of [items](#items). Up to 9 rows, counting BACK. | (required) |
| `back` | `true` adds a BACK row at the bottom (B also goes back) | `true` |
| `layout` | `"panel"` or `"free"` (see [Layouts](#positions-layouts-and-text)) | `"panel"` |
| `x`, `y` | Free: the first row's place. Panel: how far the whole panel moves. (percent) | the game's |
| `spacing` | From one row to the next (percent of the screen's height) | the game's |
| `align` | `"left"`, `"right"` or `"center"` for every row | the style's (left) |
| `wrap` | Up on the first row goes to the last, down on the last to the first | `true` |
| `backdrop` | The 3D background's three layer numbers, such as `{ 6, 11, 24 }` | Special Features' (panel), Options' (free) |
| `music` | A song played when the screen opens: `music.ROGUE_LEADER_TITLE`, or `{ song = music.ROGUE_LEADER_TITLE, volume = 116 }` (`group = 88, song = 38` still works) | none |
| `new_clip_on_select` | Picking a row also changes the background movie clip (as Options does) | `false` |
| `idle_seconds` | After this long with no button pressed, `on_idle` / `idle_go` run | off |
| `idle_go` | Where to go when idle, such as `"attract_demo"` | none |
| `on_idle` | `function()` run when idle | none |
| `on_enter` | `function()` run each time the screen opens | none |
| `on_back` | `function()` run on B or BACK. Return `false` to stay on the screen. | none |
| `parent` | The game screen B goes back to, such as `"main"` | where it was opened from |
| `labels` | Texts that are not rows, such as a copyright line: a list of [labels](#labels) | none |
| `parent_row` | The row selected on `parent` when going back, from 1 (Options' GAME SETTINGS is 3) | 1 |

### Labels

A label is text on a screen that can't be selected, such as a copyright line or a hint. Labels go
in the screen's `labels` list (in `menu.screen` or `menu.replace`).

| Field | What it is |
|---|---|
| `text` | The text. A string or a function (asked each time the screen opens). The game's font has capital letters, digits and common punctuation; write `(C)` for a copyright sign. |
| `key` | A game text key: its words and style (instead of `text`, or for its style) |
| `x`, `y` | Where it goes, in percent of the screen (needed unless `node` is given) |
| `node` | Puts it on a backdrop node instead, so it folds with the screen (`x`, `y` then move it from there) |
| `align` | `"left"`, `"right"` or `"center"` (with `"center"`, `x` is its middle) |
| `scale` | Its size (the main menu's rows use 0.8) |
| `color` | `{ r, g, b [, a] }`, 0-255 each |

```lua
labels = {
    { text = "(C) 2026 MY MOD", x = 50, y = 95, align = "center", scale = 0.5, color = { 200, 200, 200 } },
},
```

A screen has 15 text slots in all: rows, the title, labels and the extra choices (a
[board](#boards) has room of its own).

A label's `node` must be a number, such as `node = 3`. Written as `node = n` with no `n` defined
anywhere, Lua reads `n` as nil, so the label has no node and stays at its `x`, `y`.

### menu.replace(screen, def)

Builds one of the game's own screens in Lua instead of the game's code. It stays on the game's own
screen number, so the game's transitions work as before. For now these can be replaced, once
each: `"main"`, `"options"`, `"rogue_leaders"`, `"game_settings"` and `"sound_settings"`
(`menus\main.lua`, `menus\options.lua`, `menus\rogue_leaders.lua`, `menus\game_settings.lua`,
`menus\sound_settings.lua`). Video Settings is
still the game's own (its progressive-scan switch drives the video hardware).

It takes the same `def` as `menu.screen`, except that `back` defaults to `false`. Mark the BACK
item with `is_back = true` instead, and set `parent` for where B goes.

```lua
menu.replace("options", {
    backdrop = { 6, 11, 24 },
    title_key = "FrntEnd_opts_main_options", title_node = 3,
    parent = "main", parent_row = 2,
    new_clip_on_select = true,
    on_back = function() game.save_settings() end,
    items = {
        { key = "FrntEnd_opts_main_rogueLeaders", node = 4, icon_node = 5, go = "rogue_leaders" },
        -- ...
        { key = "FrntEnd_opts_main_back", node = 16, icon_node = 17, is_back = true },
    },
})
```

Items other mods add with `menu.extend` are added after the replaced screen's own items.

### menu.open(name)

Opens a screen made with `menu.screen` (or a replaced one by its name). B and BACK go back to the
screen it was opened from.

### menu.back()

Goes back, as B does.

### menu.go(screen)

Opens one of the game's screens by name or number. Only the safe ones listed under
[Screens](#screens) work; the others crash when opened out of their flow. The "restore defaults?"
questions (`"game_settings_defaults"`, `"sound_settings_defaults"`) open over the screen showing,
as the game does, and their NO comes back to the row that was selected.
`"multiplayer"` (2026-12-22; also as an item's `go`) opens online co-op's first page (upstream's, coop_menu.cpp: the
game's own OPTIONS look): its BACK comes back to the screen it was opened from, on the row that was selected. Only in a
build with online co-op (`menu.is_multiplayer()`); elsewhere it does nothing (logged).

### menu.is_multiplayer()

`true` when this build has online co-op (its libraries were there when it was built: `tools\build_netdeps.ps1`). The
Lua main menu shows MULTIPLAYER, its last row, only then. Added 2026-12-22.

### menu.refresh()

Builds the Lua screen that is showing again, keeping the selected row. Texts given as functions
change.

### menu.current()

The game's screen number now (see [Screens](#screens)).

### menu.lua_screen()

The name of the Lua screen showing, or `nil`.

### menu.cursor()

The selected row, counting from 1.

### menu.passcode(code, function)

Adds a passcode of the mod's own to the game's Passcodes screen. `code` is 1 to 8 of the letters
A-Z, `!` and `?` (lower case is made upper case). When it is entered, the game's accept sound
plays, the letters are cleared and the function runs. Mod codes are checked before the game's own,
and two mods can't use the same code.

```lua
menu.passcode("SHIPS", function()
    print("SHIPS entered")
    menu.open("ship_test")
end)
```

### menu.SCREEN

A table of the safe screen names and their numbers, such as `menu.SCREEN.options` (6).

### A 3D ship in the menus (menu.ship)

Added 2026-12-04, 🟡 shows (2026-12-04), S-foils not moving yet (thread "Show live 3D ships in menus"). Code: `src\runtime\menu_ship.cpp`. Test mod:
`mods\menu_ship_test` (an X-wing on the main menu, turning, opening and closing its S-foils).

A real ship model in the front-end menus, in place of the flat pictures the game uses (its menu X-wing and B-wing
are cut-out wing pictures moved by an animation). The model is the game's hangar ship, `plCraft/<craft>_ha` in
`data.dat`, loaded the first time it is asked for (about a second), and its S-foils move with the ship's own
animation. Several ships can show at once, each with its own `id`. Each stands in front of the menu camera, as the menu's own pieces do (they are placed in the camera's own
space, not the world). With `ortho = true` it is drawn in the menu's flat (orthographic) pass with its X-wing
cards, with no perspective. One ship at a
ship per `id` (two of one craft share its loaded model); they go when the front end ends (a mission starts) and come
back by themselves on the next menu frame while a mod still asks for them.

```lua
events.on("menu.enter", function(screen)
    if screen == 4 then  -- the main menu
        menu.ship({ id = "left", craft = "xwing", x = -8, distance = 30, spin = 15, foils_loop = true })
        menu.ship({ id = "right", craft = "bwing", x = 8, distance = 30, spin = -15 })
    else
        menu.ship(nil)
    end
end)
```

| Function | What it does |
|---|---|
| `menu.ship(def)` | Shows the ship `def.id` (or moves / turns it). Fields left out keep their last value; another `craft` loads that ship |
| `menu.ship(id, nil)` | Removes that ship (`false` too) |
| `menu.ship(nil)` | Removes every ship (`false` too) |
| `menu.ship_foils(t [, speed [, id]])` | Moves the S-foils of every ship (or only `id`) to `t` (0 to 1 of the ship's animation) at `speed` whole moves a second, and stops `foils_loop` |
| `menu.ship_info([id])` | `{ id, craft, model, shown, foils, look, error }` (`look`: the look's table, when it has one), or `nil` when that ship is not asked for |

`def`:

| Field | What it is | Default |
|---|---|---|
| `id` | Which ship: any name; one ship per id | `"ship"` |
| `craft` | `"xwing"`, `"bwing"`, `"awing"`, `"ywing"`, `"tie"`, `"vader"`, `"falcon"`, `"shuttle"`, `"slave"`, `"snowspeeder"`, `"nsf"` (the `plCraft/<craft>_ha` models) | needed the first time |
| `ortho` | `true`: flat, in the menu's orthographic pass (x, y, `scale` in screen pixels, about -320 to 320 by -224 to 224); `false`: perspective | `false` |
| `x`, `y` | Right and up of the screen's middle (model units; pixels with `ortho`) | 0, 0 |
| `distance` | How far ahead of the camera (the menu's X-wing cards stand 110 to 190 away; with `ortho` only the depth order, 0 to 1000) | 30 |
| `yaw`, `pitch`, `roll` | Degrees. 0, 0, 0 = its nose at the camera (try `yaw = 180` if it shows its back) | 0 |
| `spin` | Degrees a second it turns round (added to `yaw`) | 0 |
| `scale` | Its size (with `ortho`: screen pixels per model unit, try 10 to 20) | 1 |
| `foils` | Where its S-foils go, 0 to 1 of the ship's animation (which end is open is a guess: try both) | 0 |
| `foil_speed` | Whole moves a second | 1 |
| `foils_loop` | `true`: back and forth by itself | `false` |
| `foils_hold` | Seconds it rests at each end while looping | 1.5 |
| `look` | `"wireframe"` (or `true`): drawn as a hologram, the other [look fields](#model-looks) (`colour`, `alpha`, `width`, `crease`, `fill`, `hidden`, `flicker`, `layer`) go in the same table; `"none"` or `false`: its own look again. Added 2026-12-12, unbuilt | none |

A ship that can't be loaded (a wrong `craft`) is written to the session log (`menuship` lines) and shows in
`menu.ship_info().error`. Ctrl+R in the menus reloads the mods; the ship comes back with the new numbers.

### Model looks

Added 2026-12-12, unbuilt (thread "Add wireframe menu models mod", backlog 57). Code: `src\runtime\model_look.cpp`
(which objects), `src\runtime\gfx\wireframe.cpp` (the lines), the ModelDraw hook in `terrain.cpp`. Mod:
`mods\menu_holograms`.

Any object's model can be drawn another way instead of as it is. The one look so far is `"wireframe"`: glowing lines
along the model's outline and creases, like a hologram, with an optional see-through fill. The seams between flat
panels get no line, so the lines read as the ship's shape rather than every triangle. Lines are added onto the picture
(they glow), keep the same width on screen at any distance, and by default the ship is see-through (the lines on its
far side show). Its engine glows still draw.

```lua
-- a hologram ship in the menus
menu.ship({ id = "holo", craft = "xwing", x = -10, distance = 26, spin = 20,
            look = "wireframe", colour = { 90, 210, 255 }, fill = 0.08, flicker = 0.25 })
-- any object in a mission
world.set_look(h, { look = "wireframe", colour = { 255, 160, 60 }, width = 2 })
world.set_look(h, nil)   -- back to its own look
```

| Function | What it does |
|---|---|
| `world.set_look(handle, look)` | Draws that object's model with the look (any object, as `world.set_position` takes it). Fields left out keep the object's current look's values (or the defaults). `true`, or `false, why` |
| `world.set_look(handle, nil)` | Its own look again (`false` or `{ look = "none" }` too) |
| `world.get_look(handle)` | The look's table (all fields), or `nil`: drawn as it is |
| `menu.ship{ ..., look = ... }` | The same for a [menu ship](#a-3d-ship-in-the-menus-menuship): the look fields go in its table |

`look`:

| Field | What it is | Default |
|---|---|---|
| `look` | `"wireframe"` (the only one so far) | `"wireframe"` |
| `colour` | `{ r, g, b }` 0 to 255 (`color` too) | `{ 89, 217, 255 }` (cyan) |
| `alpha` | Line brightness, 0 to 1 | 1 |
| `width` | Line width in pixels of the 640-wide picture (0.25 to 16) | 1.5 |
| `crease` | Degrees: where two faces turn less than this, their shared edge gets no line. Lower = more lines; 0 = every triangle edge | 25 |
| `fill` | 0 to 1: the faces as a see-through tint of the colour (0 = lines only) | 0 |
| `hidden` | `true`: the faces hide the lines behind them (a solid wire look, nothing behind it shows through either) | `false` |
| `flicker` | 0 to 1: how much the brightness shimmers | 0 |
| `layer` | `"front"`: where the model draws. `"backdrop"`: also where the model draws, but with no depth test at all, so nothing drawn before hides it and everything drawn after covers it (`hidden` does nothing there). In the menus it also stays under the background video: a model that draws after the video in a frame has its lines drawn just before the next frame's video (a marker in MovieDraw? 7FD30D98), so a `menu.ship` sits over the backdrop and under the video like the blueprint drawings in the game's own menu art | `"front"` |

Notes: a look is forgotten when its object is gone; Ctrl+R takes off the looks Lua set (`menu.ship` puts its own back
on the next frame). An object is matched by its model, or by a model drawn at its place (so attached parts drawn there
get the look too). The mini camera's view draws it as it is. Big models cost CPU each frame
(the lines are placed from the triangles every frame; which edges get lines is worked out again every 120 frames or when the model changes; up to 60000 triangles).

---

## multiplayer

Online co-op for the game's own menus (`src/runtime/lua_coop.cpp`; its screen is `menus\multiplayer.lua`, the MULTIPLAYER
row of the Lua main menu). Added 2026-12-22, new file (CMake runs again), 🟡 untested in game. The functions marked * work only
in `menus\*.lua` and the built-in tools: from a mod they are an error, so a mod can't open a connection by itself.

| Function | Does |
|---|---|
| `multiplayer.is_available()` | `true` when this build has online co-op (as `menu.is_multiplayer()`) |
| `multiplayer.get_status()` | `{ active, hosting, linked, failed, code, text, partner, ping, follow, spectators }`: a game is open or being joined, you host it, the partner is here, it ended in an error; the host's code (`""` until there is one), the state in words (English), the partner's name, the round trip in ms (-1 unknown), and `follow`: this player joined and has a pilot, so the game goes on to the host's SELECT MISSION; `spectators` (2026-12-23): the open or joined game's host allows spectators |
| `multiplayer.get_options()` | `{ listed, direct, spectators }`: your game is in the list of open games; a direct connection is allowed (faster, but the partner can see your internet address); spectators are allowed in a game you host (off by default; no one can watch yet, a full game still takes no one else) |
| `multiplayer.set_options({ listed =, direct =, spectators = })` * | Changes and saves them (any may be left out). A game already open keeps what it was opened with |
| `multiplayer.host()` * | Opens a game with these options |
| `multiplayer.join(code)` * | Joins a game; `false` when `code` can't be one |
| `multiplayer.is_code(text)` | `true` when `text` could be a code (6 letters and numbers) |
| `multiplayer.close()` * | Closes your game, or leaves the partner's |
| `multiplayer.copy_code()` * | The host's code to the clipboard; `true` when it was |
| `multiplayer.get_rooms()` * | The open games as last heard: a list of `{ code, name, about, players, max, same_version, spectators }` (`spectators`: its host allows them; false for a host on an older build), and how many lists have come so far (a new number: a new list). Asking keeps the list coming, about every 4 s |
| `multiplayer.refresh_rooms()` * | Asks for the list now (at most once a second) |

## Items

The rows of a screen (`items = { ... }`) and what `menu.extend` takes.

| Field | What it is |
|---|---|
| `text` | The row's text. A string or a function. |
| `key` | A game text key: the game's own text and its style |
| `on_select` | `function(row)` run when the row is picked (row counts from 1) |
| `go` | Where picking it goes: a game screen's name (`"options"`) or one of your screens' names |
| `is_back` | This row is the screen's BACK, so B picks it too |
| `start` | The START button also picks this row while it is selected (START GAME) |
| `x`, `y` | The row at a place of its own (percent). With `node`: how far it is moved from the node |
| `node` | The row sits on this backdrop node (the game's Options layout) |
| `icon_x` | Moves the row's spinning icon across (percent; Rogue Leaders' BACK: `-7.8`, 50 of the game's 640 to the left) |
| `icon_node` | The row's spinning icon sits on this backdrop node |
| `scale` | The text's size (the main menu uses 0.8) |
| `align` | `"left"`, `"right"` or `"center"` |
| `sound` | The sound A plays on it, such as `sfx.SELECT` (default: select, or back on a BACK row; B always plays back) |
| `flash` | `false`: no selection flash when picked (the settings screens' rows) |
| `volume` | `"music"`, `"fx"` or `"speech"`: picking it opens the game's volume slider for it |
| `choices` | The row shows one of several values (see below) |
| `value` | With `choices`: `function()` returning which choice to show, from 1 |
| `on_change` | With `choices`: `function(step)` run on A, left or right (`step` is 1, or -1 for left) |
| `unlock` | The row is only there once the game's save has this unlock, such as `"music_hall"` (names under [profile](#profile)) |
| `visible` | `function()`: the row is left out while it returns `false` or `nil` (asked each time the screen opens) |

An item needs `text`, `key` or `choices`, and `on_select`, `go`, `is_back`, `volume` or `choices`.

### Boards

A board is rows of texts in columns, one page of rows at a time, as the Rogue Leaders screen shows
the ten best pilots five at a time. Left and right turn the page (with the move sound), and it also
turns by itself; the rows slide out and the next page's slide in, as the game's do. A screen gets
one with `board = { ... }` (in `menu.screen` or `menu.replace`). See `menus\rogue_leaders.lua`.

| Field | What it is | Default |
|---|---|---|
| `columns` | The texts of each row, left to right: a list of cells (below) | needed |
| `rows` | Rows on a page | 5 |
| `pages` | How many pages | 1 |
| `page` | The page shown first: a number, or `function()` returning one | 1 |
| `auto_turn` | Seconds a page stays before the next comes by itself; `false`: never | 5.6 (the game's) |
| `y`, `spacing` | The first row's y and the space between rows (percent) | 30.2, 10.4 (the game's 145 and 50) |
| `slide` | How far the rows slide when the page turns (percent) | 104 (the game's 500) |
| `caption` | A text over the page (FIRST FIVE): a cell, its `text` is `function(page)`, its `y` its own | none |

A cell (a column, or the caption):

| Field | What it is |
|---|---|
| `text` | A string, or `function(page, row)` returning the text (row and page count from 1). Asked each time a page is filled. |
| `x` | Where it goes across (percent), or `function()` returning it (asked as the screen opens) |
| `y` | Moves it down from the row's y (percent; may be negative) |
| `align` | `"left"` (default), `"right"` or `"center"` |
| `scale` | Its size |
| `color` | `{ r, g, b [, a] }` |
| `offset` | `{ x, y }`: the text's own offset (percent), as the game sets on two-line texts |
| `slide` | `1` (default): comes in from the top and leaves at the bottom; `-1` the other way; `0` stays still |
| `visible` | `false`, or `function()` returning false: the column is not shown (asked as the screen opens) |

Besides letters, texts may hold the game's own control characters: `"\n"` (a new line), `"\1"`
(the game puts it before a pilot's name), `"\4"` (before a number) and the icons `"\16"`, `"\17"`,
`"\18"` and `"\24"` (over Rogue Leaders' medal columns: bronze, silver, gold, aces, as far as we can
tell from their order). Other bytes show as `?`.

The game's places are in a 640 x 480 space; to use its numbers, turn them into percent:

```lua
local function px(x) return x * 100 / 640 end
local function py(y) return y * 100 / 480 end
board = {
    pages = 2, rows = 5, y = py(145), spacing = py(50),
    columns = {
        { x = px(115), align = "right", scale = 0.7, text = function(page, row) return game.leaders()[(page - 1) * 5 + row].name end },
    },
},
```

A board can have up to 58 texts (rows x columns, plus the caption).

### Rows with choices

A row can show one of several texts, such as Game Settings' ON and OFF. Each choice is a text
(`"ON"`) or `{ key = "FrntEnd_...", text = "...", color = { r, g, b, a } }`. They all sit on the
row's place; the one `value()` returns is shown. A, left or right play the select sound and call
`on_change(step)`, and the shown text follows `value()` again. A screen has 15 text slots in all
(rows, title and the extra choices).

```lua
{
    node = 2,
    choices = {
        { key = "FrntEnd_opts_gameSettings_rumbleOn" },
        { key = "FrntEnd_opts_gameSettings_rumbleOff", color = { 255, 255, 255, 255 } },
    },
    value = function() return settings.get_game("rumble") and 1 or 2 end,
    on_change = function(step) settings.set_game("rumble", not settings.get_game("rumble")) end,
}
```

---

## Where the player is (nav)

Added 2026-12-11 (thread "Overhaul the menu structure and navigation"), untested. Every screen belongs to a stage:
**MENU** (the intro, main menu, settings, EXTRAS, mods' pages), **MISSION SELECT** (the game's mission grid or the Custom
Missions room), **HANGAR** (the game's craft select, or a custom level with `"stage": "hangar"`), **MISSION** (the 3D
game; **EDITOR** while the level editor runs) and **PAUSE** (over a mission). A custom level and the Custom Missions room
remember the menu page they were opened from, and leaving them (pause QUIT, `level.exit()`, the award screen, B in the
room) goes back there: the main menu comes up first, then that page at once with its row selected (B from it goes to
the main menu). The game's own missions keep the game's ways back (to the mission select).

A line top left (under the FPS) says where you are: `On: MENU, options`, `On: HANGAR, hangar/hangar, RETURN: EXTRAS`,
`On: PAUSE, MISSION my_missions/ison, RETURN: MISSIONS`. A developer tool: only in developer mode (F1 > GAMEPLAY >
DEVELOPER > Where you are, settings.ini `nav_debug`); the public build has no line, and `nav.debug` does nothing there.

| Function | What it does |
| --- | --- |
| `nav.current()` | `{ stage = "MENU", screen = "options", back = "main" }`: the words of the debug line (`back` is `""` where the game decides) |
| `nav.debug(on)` | The debug line on / off for this session; `nav.debug(nil)` goes back to the setting. Developer mode only: a no-op in the public build |

## Languages (lang)

Added 2026-12-11 (thread "Overhaul the menu structure and navigation"); 2026-12-21 (thread "Localization"):
`lang.get` replaces `tr`, and **no player-visible text is written in a mod's Lua or in the exe** any more: English
lives in `text\en.lua` like every other language. There is **one language for the whole game**: settings.ini
`language=` (en, es, fr, de, it, pt), chosen in **F1 GAME > Language** or with `lang.set`. Changing it reloads Lua (as
Ctrl+R), so every screen and mod is built again in it. On the European and Japanese discs it also picks the game's own
text (briefings, subtitles) from the next start: es / fr / de / it that language, en English, pt the disc's own.
Code: `src/runtime/lang.cpp`. Check a folder's keys with `python tools\check_lang.py` (every `lang.get` key in its
`en.lua`; `-v` lists what each language still lacks).

Texts live in `text\<code>.lua` in the mod's own folder (`mods\<mod>\text`, a built-in tool's
`leveleditor\<tool>\text`; the game's own screens and the engine: `menus\text`):

```lua
-- English is the base: copy this file as <code>.lua to translate
return {
    MY_PAGE = "MY PAGE",
    SHIPS_LEFT = "%1 SHIPS LEFT",        -- %1 %2 ...: lang.get's extra arguments
    LONG_HELP = "a long text "
        .. "over two lines",
    ["ANY KEY"] = "text",
}
```

The file is read as data (never run): keys and quoted texts only, `..` joins texts, `--` comments. Where a text is
looked for, in order: the chosen language's file in the mod's own folder, its `en.lua`, then the shared libraries'
`leveleditor\_lib\text` (the `require("core.x")` libraries run in the requiring mod, so their texts are every mod's
second place to look), then the key itself (and the log names the missing key once).

| Function | What it does |
| --- | --- |
| `lang.get(key [, a, b, ...])` | The text for `key` in the game's language from this mod's `text\<code>.lua` (else English, else the key); `%1`, `%2` ... become `a`, `b` ... (`lang.get("PAGE_N_OF_M", 1, 3)`) |
| `lang.code()` | The game's language code, such as `"fr"` |
| `lang.set(code)` | Chooses the language (saved; Lua reloads); `false` for an unknown code |
| `lang.list()` | `{ { code = "en", name = "ENGLISH", on = true }, ... }` |

Each mod has its own `lang` table (its `get` reads its own folder); the console's global `lang.get` reads `menus\text`.

- **mod.json**: its English texts stay in mod.json (they are the base). Another language translates them in the mod's
  `text\<code>.lua` by these keys: `MOD_NAME`, `MOD_DESCRIPTION`, `SETTING_<key>` (the setting's label),
  `SETTING_<key>_HELP`, `SETTING_<key>_<choice value>` (a choice's label), `HEADING_<n>` (the n-th heading, from 1).
- **The game's own texts** (`key = "FrntEnd_..."` on menu rows, `game.text`): the disc has them in English only;
  `menus\text\<code>.lua` may give them by the same key name, and then rows show those words in the key's style.
- **The game's menu font has no accents**: on the game's own menu screens `É` shows as `E` (and `ß` as `ss`). Windows
  (`ui.window`, the launcher) show them.
- **Engine texts** (F1 menu, launcher, BACK rows, window hints, `SCREEN_<NAME>` page names, ...) come from
  `menus\text`; the level editor's C++ windows from `leveleditor\level_editor\text` (with the editor's Lua texts).
- es, fr, de, it, pt: the starter texts from 2026-12-11 (EXTRAS, Custom Missions, the game's Options rows) are
  machine translated (please check); everything newer shows in English until translated.

## sfx

### sfx.play(id [, volume [, group]]) and sfx.stop(group)

Plays a game sound. `volume` is 0–127. In the menus it is the menus' queue (default 64). In a mission it goes through the
mission's queue at the next frame (default 64, at most 8 a frame). Ids are 0–521, the game's whole sound table (522
entries; a mission takes 1–521: 0 is the empty entry and raises an error, as does 522 and up). Every one is safe: the sound
test map played 1–511 in one level (2026-12-18), and 0x200–0x209 played in a mission and in the menus (2026-12-19). Which id
is which sound, and what plays it in the game: debug\sound_catalog\SOUNDS.md (api only). `group` (a name, missions only): `sfx.stop(group)` stops the ones of that
group still playing (the trigger zones' SOUND stops when the zone is left). API 2.0: `hud.sound` and `hud.stop_sounds`
are now `sfx.play` and `sfx.stop`.

| Name | Sound |
|---|---|
| `sfx.SELECT` | Picking a row (0x1E1) |
| `sfx.BACK` | Going back (0x1E2) |
| `sfx.ACCEPT` | Accept (0x1E3) |
| `sfx.REJECT` | Reject (0x1E4) |
| `sfx.MOVE` | Moving the selection (0x1E5) |

Any sound number from 0 to 521 works. `debug\sounds.txt` names every one of them (hand-written names, then the sound
catalog's: `tools\merge_sound_catalog.py`), and the SOUND BROWSER (`ui.pick{kind = "sound"}`) lists them all. The
hand-written ones are also in `sfx` (such as `sfx.MENU_SELECT`, the same sound as `sfx.SELECT`, and
`sfx.INCOMING_MISSILE_WARNING`): see [Constants](#constants).

### sfx.get_name(id) and sfx.set_name(id, name [, category])

(2026-12-19) `sfx.get_name(id)` gives the sound's name and category as the SOUND BROWSER lists them (`"Laser Fire Trail
Off", "weapon"`; an unknown one `"unknown 0x1F3", "unknown"`), or `nil` (no name). `sfx.set_name(id, name [, category])`
renames it for this session: the SOUND BROWSER of every mod (`ui.pick{kind = "sound"}`) shows the new name at once.
Without `category` the sound keeps its own; `name = ""` brings back the built-in name. Names up to 120 bytes, categories up
to 40. Both take ids 0–521 and raise an error for others. A name lasts until the mods reload; to keep it, the mod saves it
(the `sound_namer` mod: `data.write_file`, merged into `debug\sounds.txt` by `tools\merge_sound_catalog.py`).

### events.on("sfx", function(e))

(2026-12-19) Every sound the game starts, once a frame after it started (the game's play calls, hooked): `e = {id, how,
from, x, y, z}`.

| Field | Meaning |
|---|---|
| `id` | The sound, 1–521 (as `sfx.play`). |
| `how` | `"2d"` (heard everywhere: menus, radio, the HUD), `"3d"` (from a place: `x, y, z`), `"at"` (the game's other 3D call), `"loop"` (a looping emitter starting: engines, hums; once when it starts, not each time it loops). |
| `from` | The game code address that played it (which object / function), for research. |
| `x, y, z` | World position of a `"3d"` sound; `nil` for the others. |

Up to 64 a frame are kept (a level's start sets off many loops at once: the rest are dropped). With no mod listening it
costs nothing (the hooks return at once): Hoth with the event unused ran as fast as without the hooks (BUGS-AND-FIXES
2.175). Sounds the mod plays itself (`sfx.play`) come through too.

```lua
events.on("sfx", function(e)
    local name = sfx.get_name(e.id) or "?"
    print(string.format("0x%03X %s (%s)", e.id, name, e.how))
end)
```

The `sound_namer` mod (developer mode) is the sample: a live list of the last 20 sounds with names and play counts, and C
opens a namer (name, category, unsure, replay, next unknown) that saves to `mods\sound_namer\names.json`; see its README.

---

## music

### music.set(song [, { volume = 116, fade = 0.5 }])

As `music.play`, but the song playing fades out while this one fades in over `fade` seconds (default 0.5; 0 is a cut),
the way an official level's script switches its music (Ison Corridor: 5 s after its intro, Dogfight Action, fade 0.5).
A song that already plays goes on. Added 2026-12-10, unbuilt.

```lua
music.set(music.DOGFIGHT_ACTION, { volume = 80, fade = 0.5 })
```

### music.stop()

(2026-12-24) In a mission: the music stops now, until the next song (`music.set`, `music.play`, the mission graph's). An older build has no such function: `if music.stop then music.stop() end`.

### music.play(song [, volume])

Plays a song, in the menus or in a mission. `song` is one of the `music` names (its MusyX song id), such
as `music.BATTLE_OF_YAVIN_1` or `music.HYPERSPACE`; the song's group is looked up for you.
`volume` is 0–127 (default 116, what the main menu uses). The song plays until another one starts.

```lua
{ text = "YAVIN MUSIC", on_select = function() music.play(music.BATTLE_OF_YAVIN_1) end }
```

Also in `music`: `music.group(song)` (its MusyX group), `music.cue(song)` (its cue number, what level
scripts use), `music.kind(song)` (`"mission"`, `"menu"`, `"cutscene"`, `"jingle"` or `"unknown"`),
`music.label(song)` (its title, `"The Battle Of Yavin I"`) and `music.name(song)` (`"BATTLE_OF_YAVIN_1"`).

It plays in a mission too (since 2026-12-02: `lua_menu.cpp` missionFrame, called from hle_game.cpp after the Lua update). Since 2026-12-10 a song in a mission goes to the mission's music channel, the one the level scripts and cutscenes use (MissionMusicPlay? 7FD4D144), so it replaces the level's song instead of playing beside it; a song that already plays there goes on. Every song can play anywhere: all songs are loaded at boot (`sound_memory.cpp`, 2026-12-02); before that a song the level hadn't loaded stayed silent.

---

## game

### level.load(level)

Leaves the menus and starts a level straight away, with no hangar or briefing. `level` is the
number of its `lvlPackNN` file, 0–16 (see [Levels](#levels)). Leaving the level goes to Select
Mission, on the last profile used.

```lua
{ text = "BATTLE OF HOTH", on_select = function() level.load(levels.BATTLE_OF_HOTH) end }
```

### game.state()

The game's state as a number: `game_state.PLAYING` (0), `game_state.LOADING_OR_CUTSCENE` (1),
`game_state.PAUSED` (2) or `game_state.FRONT_END` (3). (Mods run in the menus for now.)

```lua
if game.state() == game_state.PAUSED then ... end
```

### game.is_developer()

`true` while developer mode is on (F1 > GAMEPLAY > DEVELOPER). Always `false` in the public build, which has no developer
tools. Put test keys, debug
texts and other things not meant for players behind it. Switching the setting reloads the mods, so checking it once
when the mod loads is enough. Added 2026-12-13.

### game.save_settings()

Saves the game's options to the memory card if any changed, as the game's Options screen does on
its way out.

### settings.get_game(name)

`true` or `false`: one of the game's settings. The names: `"cockpit"`, `"enemy_cam"`, `"roll"`,
`"level"`, `"crosshair"`, `"rumble"` (Game Settings) and `"stereo"` (Sound Settings).

### settings.set_game(name, on)

Changes a setting as the settings screens do (it is marked as changed, so leaving Options saves
it). `"stereo"` also switches the sound output.

### game.volume(name)

The volume the slider shows for `"music"`, `"fx"` or `"speech"` (read only for now).

### game.text(key)

The game's own text for a text key, such as `game.text("FrntEnd_opts_leaders_firstFive")` ->
`"FIRST FIVE"`; `nil` when the game has no such key. Letters outside plain ASCII come back as `?`.

### game.leaders()

The Rogue Leaders list from the save: the ten pilots, best first (read only). Each entry:

| Field | What it is |
|---|---|
| `name` | The pilot's three letters |
| `mission` | The mission shown for the pilot (the game's text, such as the mission's name); `level` its number in the game's list |
| `rank` | The rank title, `"Trainee"` to `"Galactic Allied Commander"`; `rank_level` 1-17 |
| `bronze`, `silver`, `gold` | Medals |
| `aces` | The 4th column, shown with ace mode on |
| `score` | 3 per bronze, 6 per silver, 10 per gold (what the rank comes from) |
| `flags` | The entry's flag byte (any of 0x3C: one rank higher at the top) |
| `you` | `true` on the pilot just played (after a game over the game marks that row) |

The list also has `you` (that pilot's place, 1-10, or nil) and `ace_mode` (true with ace mode on).

```lua
local list = game.leaders()
print(list[1].name, list[1].rank, list[1].gold)
```

---

## In a mission

These work while you fly a mission (from the moment your craft appears until the mission or its part
ends). Outside one, `player.craft()` is `nil` and bindings do nothing.

### player.craft()

The craft you fly, by its id (`"xwing"`, `"speeder"`, ...), or `nil`.

### player.can_swap()

`true` when a swap can start now. Otherwise `false` and why: `"no craft"`, `"paused"`, `"not flying"`
(a cutscene, docking, dead), `"loading"` (a swap is already loading), `"the game is changing craft"`.

### player.swap_craft(craft [, options])

Swaps the craft you fly, mid mission, through the game's own code: same place, speed and share of
health. Flying, or landed (`player.land`: the new craft stays landed, 2026-12-22). The new craft's files load first (about 0.2 s), so the swap ends a few frames later; listen
for `craft_swapped` / `swap_failed`. Returns `true`, or `false` and why (as `can_swap`, plus
`"already flying it"`).

| Option | What it does | Default |
|---|---|---|
| `keep_health` | `true`: the new craft gets the share of health you had; `false`: full health (2026-12-22: before, `false` left the old craft's health number, over the new craft's full health) | `true` |
| `wingmen` | `"keep"`: they stay in their craft. `"match"`: they change to your new craft, as the game's swap logo does. A craft id (`"ywing"`): they change to that craft. Only wingman crafts work (X-wing, A-wing, B-wing, Y-wing, snowspeeder, TIE fighter), and only when the level has a wingman record of that craft; otherwise they keep theirs and `wingmen_swapped` reports `-1`. Untested in game | `"keep"` |

```lua
local ok, why = player.swap_craft("ywing")
```

The Falcon gun turret (`"falcongun"`) can't be flown.

### player.swap_wingmen(craft)

Both living wingmen change to `craft` now, without swapping yours (same place and heading; the game
deletes and recreates them, as its swap logo does). Returns `true`, or `false` and why
(`"no Y-wing wingmen in this level"`). Listen for `wingmen_swapped(craft, n)`: `n` wingmen now fly
it, `0` none were alive, `-1` the level has no wingman record of that craft. Untested in game.

```lua
player.swap_wingmen("speeder")
```

### player.swapping()

`true` while a swap is loading.

### player.land([spot [, options]]) / player.take_off()

(2026-12-22, `player_land.cpp`) Your craft lands and takes off again through its own landing and launch states, the
ones the game's ship-swap cones use: any mod can set the player down anywhere (a "land anywhere" mod) or make a swap
point of its own.

- `player.land(spot, options)`: from flying (`player.get_state()` 0) the craft folds its wings / S-foils and eases
  down over 3 s onto `spot`, then stands there landed (state 5: no speed, no control). `spot` is `{ x, z [, y] [, yaw] }`;
  left out, right below the craft. Without `y` it sets down on whatever stands there (the ground, a platform, a roof),
  its middle `height` over it (option, default 4). `yaw` (degrees, also as an option): the way it faces; default its own
  heading. It always lands level.
- `player.take_off()`: from landed (state 5) it rises straight up for 3 s, speeding up (wings opening), then flies on
  at cruise speed (state 4, then 0).
- Both return `true` (it starts at the next frame), or `false` and why: `"no craft"`, `"not flying"` / `"not landed"`,
  `"a landing or take-off is waiting"`.
- When it is done: `player.get_state()` (3 landing, 5 landed, 4 taking off, 0 flying) or `events.on("player_state")`.
- `player.swap_craft` works while landed (since 2026-12-22): the new craft stays landed, for `player.take_off`.

```lua
-- land where you are, swap to a Y-wing on the ground, take off
player.land()
events.on("player_state", function(now)
    if now == 5 then player.swap_craft("ywing") end
end)
events.on("craft_swapped", function() player.take_off() end)
```

### crafts.list()

Every craft: a list of `{ id = "xwing", name = "X-WING", index = 0, swappable = true, wingman = true }`.
`wingman` is true in a mission when the level has a wingman record of that craft (so
`player.swap_wingmen` and `wingmen = "match"` can use it).

After the game's crafts come the **craft variants** (2026-12-15, craft_variant.cpp): `{ id = "tie_bomber", name =
"TIE BOMBER", base = "tie", variant = true, model = "rs:TieBomber_ply", stats = "playercraft_tie_bomber", swappable = true, wingman = false }` (no `index`).

### Craft variants

A craft variant is one of the game's player crafts (its `base`: the cockpit, flight, weapons, sounds and HUD stay that
craft's) drawn outside as another model, the way `player.skin` draws one. Built in: `tie_interceptor` and `tie_bomber`,
the disc's own TIE interceptor and TIE bomber models on the player TIE fighter (its cockpit kept), and `vwing`, the custom model
`objects\models\vwing.glb` on the snowspeeder (its cockpit kept). Each variant has its
own **stats file**, `objects\playercraft_<id>.json` (`stats`): while it is flown, the base craft takes its values from
that file (speeds, handling, health, weapon files, Hardpoints, ...; a field it leaves out is the base file's), and your
health keeps its share of the new maximum. The built-ins' files (and their weapon files) are written once, at the first
level load, then they are yours to edit (the stats tools show them as `playercraft_tie_interceptor` /
`playercraft_tie_bomber`):
- **TIE interceptor**: the A-wing's speeds and handling; the TIE's two guns silent (`gun:2` / `gun:3` `"none"`: its guns
  sit below its middle) and its lasers from the Ship Editor's four `gun` nodes of the TIE interceptor (class 0x25,
  `nodes\class_25.json`: `"Nodes": "0x25"`, `"Point": "nodes:gun_1"` ...; see Hardpoints `nodes:`).
- **TIE bomber** (2026-12-15, Rebel Strike's player TIE Bomber, `API\research\tie-bomber\TIE-BOMBER.md`): the model
  `rs:TieBomber_ply` (from a Rebel Strike disc), else the disc's AI bomber `rl:tiebomber@full`; RS's stats (MinSpeed
  78.975, MaxSpeed 197.44, SpeedLimitA 138.21, Health 180, TurnRate 40, PitchRate / RollRate 30, BankLimit 60 /
  BankLimitLow -60) and RS's chase and cockpit cameras (`CameraChase` / `CameraCockpit`). No lasers. Primary
  `weapons\missile_tie_bomber.json`: hold-to-lock homing missiles on the fire button (LockOn primary, below: Ammo 20, one
  back every second, Damage 50, Speed 500, MaxLocks 4, `"LockTargets": "fighters"`, the `rs:SFXMissile` model with its
  smoke trail and jinks, RS's TIE bomber launch sounds). Secondary `weapons\bomb_tie_bomber.json`: bombs on the secondary
  button (Ammo 12, one back every 4.5 s, Damage 100, BlastRadius 50, DropOffset [0, -3, 0], RS's bomb sounds) dropped as
  the Y-wing drops them: a TIE-based craft whose secondary is `"Fires": "bomb"` gets the Y-wing's own bomb weapon (the
  bomb camera on the first press, a bomb a press after it, the laser button leaves the view, the HUD's bomb icon and
  the bomb sight from the Y-wing's art, streamed in while it is flown).
- **V-wing** (2026-12-22, untested in game): the snowspeeder's hover, flight ceiling, speeds, handling and health. Its boost goes to 3
  times its speed (`BoostMultiplier` 3; the snowspeeder's is 1.5, so the top is 525 against 262) and draws a red see-through line
  behind each `_glow` engine (`BoostTrail`). Primary `weapons\laser_vwing.json`: both `_muzzle` barrels every shot, 15 shots a
  second, until they overheat after 2.5 s of held fire; then they are off and smoke (`_smoke`) for 2 s. Secondary
  `weapons\missile_vwing.json`: homing cluster missiles on the secondary button (`"Fires": "cluster"`, the game's own from
  Vader's TIE: Ammo 20, Damage 25, one a second). No tow cable.
- Craft file fields for such a craft (any variant or player craft but where said; all optional):

  | Field | What it does |
  |---|---|
  | `BoostMultiplier` | on the snowspeeder and its variants: how many times its speed the burst goes to (1 to 10; the game's 1.5). The shape stays: up over 1.5 s, held to 3 s, back by 4.5 s, ready again after 15 s |
  | `BoostTrail` | a colour, `"#ff2020"` or `[r, g, b]`: a see-through line of it behind each `_glow` engine of the craft's model while a boost is on. `"none"`: off |
  | `LaserMuzzles` | `"linked"`: every shot leaves from every `_muzzle` of the craft's model (each its own bolt with the full damage), `"alternate"`: from the next one in turn; aimed to meet 500 units ahead, muzzle flashes there too. Left out: the base craft's own guns and `Hardpoints` (which these replace) |

  Laser weapon file: `HeatTime`, seconds of held fire until the lasers overheat, and `CoolTime`, seconds until they fire again (default
  2). The heat also goes down while you don't fire, at the same rate. The laser power bar shows what is left; such lasers have no
  full-power shot. The model's `_smoke` objects smoke from half heat on, thickly while the lasers are off. The `no_overheat` cheat
  keeps them cool.
- Weapon file fields for these own secondaries: `AmmoRegen` (one back every that many s), `LaunchSound` /
  `LaunchSoundCockpit` (the cockpit view's), `DropOffset` (bombs: right, up, forward from the craft's middle). Craft file
  fields: `BankLimitLow`, `CameraChase` / `CameraCockpit` (`{ "Eye": [x, y, z], "Look": [x, y, z], "Value": n }`, on the
  TIE fighter's views; a part left out stays the game's).

Everything that takes
a craft id takes a variant's: `player.swap_craft("tie_bomber")` (from another base craft: a swap, then the model; from
the same base: no load, `craft_swapped` the next frame), `player.craft()` gives the variant's id while it is flown, `craft_swapped` names it,
a custom level's `player.craft` (level.json) and `level.set_craft{ craft = "tie_interceptor" }` start the level in it
(the level editor's LEVEL > PLAYER CRAFT > START CRAFT lists them; a variant is allowed with its base craft). The model
goes back on by itself after a respawn; swapping to any other craft (the plain base too) takes it off. The Ship Swap mod
lists them with the other crafts. Wingmen with `wingmen = "match"` fly the base craft.

| Function | What it does |
|---|---|
| `crafts.add_variant{ id, name, base, model, fallback, stats, scale = 1, rotate = {x, y, z}, offset = {left, up, forward} }` | (2026-12-15) A mod's own variant: `fallback` a model used when `model` can't be had (e.g. an `rs:` model with no Rebel Strike disc), `base` a flyable craft id (`"tie"`, `"xwing"`, ...), `stats` its stats file's id (default `"playercraft_<id>"`; put the file in the mod's `objects\` folder, only the fields that differ from the base's; none: the base's values), `model` any model `player.skin` takes (`objects\models\<name>.glb`, an `rs1.import` model, or a disc model `"rl:tievader"`, made on first use), `scale` / `rotate` / `offset` as `player.skin`. The same id again replaces it (not a built-in's or a game craft's id). `true`, or `false, why` |

```lua
crafts.add_variant { id = "tie_advanced", name = "TIE Advanced", base = "tie", model = "rl:tievader" }
player.swap_craft("tie_advanced")
```

The boost and the cockpit stay the base craft's. A swap keeps the speed you had; the throttle brings it into the new craft's range. While a variant is flown, a mod's own `player.skin` call is left alone until the next respawn.

### game.set_hold(on) / game.get_hold()

`game.set_hold(true)` makes the game stand still: nothing moves, no timer runs and it sees no controller,
but it keeps drawing and loading files (so a swap can load while it holds). There is no pause menu, and
the sound stays on (the music keeps playing; menu sounds are heard). `game.set_hold(false)` lets it go. A hold also ends when the mission ends and when your
mod fails. Only in a mission.

### game.set_speed(x [, options]) / game.get_speed()

Slow motion (or fast motion) for a mod. `game.set_speed(0.25)` runs the whole mission at a quarter speed:
ships, debris, timers and scripts alike. `1` is normal, the top is `4` (faster makes big frame steps,
so things can pass through walls). `game.get_speed()` gives the speed now (while easing, the eased value;
a hold is not counted). Only in a mission; outside one it is an error.

| Option | What it does | Default |
|---|---|---|
| `ease` | Seconds (real time, 0-10) to glide from the current speed to the new one (smoothstep) | `0` (at once) |
| `delay` | Seconds (0-10) to wait before the easing starts | `0` |

```lua
game.set_speed(0.15, { ease = 0.5 })               -- the ship swap panel's slow motion
game.set_speed(1, { delay = 0.5, ease = 0.5 })     -- back to normal half a second after the swap
```

The audio is not slowed. The speed is back to 1 when the mission ends. It multiplies with
`game.set_hold` and with the player's `game_speed` cheat (see [cheats](#cheats)). The sample mod
`mods\slowmo` toggles 0.25x with Left Ctrl + T; the ship swap panel uses 0.15 with a 0.5 s ease.
Confirmed in game (2026-11-30).

### game.set_fade(amount [, seconds]) / game.get_fade()

Fades the picture to black (`amount` 1) or back (`0`), or anything between, over `seconds` (default 0.25, real
time, so it also runs while the game is slowed or held). The black is the pause dim's (ScreenDim: over the picture
and the HUD); mod windows such as `ui.window` stay bright on top. `game.get_fade()` is how black it is now (0 to 1).
It is cleared when the mission ends and when the mods reload; when a custom level is left (QUIT, `level.exit`) a fade that is on stays until the host level has faded out to the menus (2026-12-02), so a mod can leave through black. The `hangar` mod fades through black while its
camera glides between Hoth and space and the sky changes. Added 2026-12-01, untested.

```lua
game.set_fade(1, 0.5)                     -- to black in half a second
timer.after(0.6, function() sky.set("endor_1"); game.set_fade(0, 0.5) end)
```

### game.set_hud(on) / game.get_hud()

`game.set_hud(false)` hides the game's own flight HUD (radar / map, targeting, the wingman d-pad menu: the HUD fade
the pause uses, held at 0) and the mod HUD panels (`hud.panel`); mod windows (`ui.window`) stay. `game.set_hud(true)`
shows them again, `game.get_hud()` tells whether it shows. It comes back by itself when the mission ends and when
the mods reload. The `hangar` mod hides it. Added 2026-12-01, untested.

### game.set_pause(on [, options]) / game.get_pause()

The game's own pause slowdown and fade (what Start does), for a mod, without the pause menu. Use it
when a mod opens something the player looks at mid-flight (a panel, a picker), instead of writing its
own stop. `game.set_pause(true)` does what the game does in the quarter second before the pause menu:

- the game slows down to a stop over 0.25 s (its frame time times 1 - t, t going 0 to 1),
- the HUD fades out with it,
- the picture darkens to half (a black layer at 50 % over the picture, HUD included; mod windows such
  as `ui.window` are drawn on top and stay bright).

It stays like that until `game.set_pause(false)`, which runs the same back to normal. There is no menu, no
pause music and the game's state stays "in play" (so `player.swap_craft` works while it is in).

`run = true` is the flag for "keep the game running normally": nothing slows, fades or darkens, the
pause is only a state the mod can read back. A mod can offer the player the choice with one option
(the ship swap mod: `PAUSE = true / false`).

| Option (`game.set_pause(true, ...)`) | What it does | Default |
|---|---|---|
| `run` | `true`: the game keeps running normally (no slowdown, fade or dim) | `false` |
| `speed` | The game's speed once the pause is in (0-1): `0` stands still like the pause menu, `0.15` a crawl | `0` |
| `time` | Seconds (real time, 0-10) for the pause to come in (linear, like the game's) | `0.25` (the game's) |
| `dim` | How dark the picture gets (0-1): `0` none, `1` black | `0.5` (the game's) |
| `hud` | `"fade"` fades the HUD out with the pause, `"keep"` leaves it | `"fade"` |
| `delay` | Seconds (0-10) before it starts coming in | `0` |

`game.set_pause(false [, {time = .., delay = ..}])` brings the game back (the same `time`, default 0.25 s;
`delay` keeps it paused that much longer first). `game.get_pause()` gives two values: `true` while a mod
pause is in or coming in, and how far it is in (0 running .. 1 fully in).

```lua
game.set_pause(true)                              -- like the pause menu: stops, HUD out, picture dimmed
game.set_pause(true, { speed = 0.15 })            -- the ship swap panel: a crawl instead of a stop
game.set_pause(true, { run = true })              -- the player chose "keep running": nothing changes
game.set_pause(false, { delay = 0.5 })            -- back half a second after the swap
local on, amount = game.get_pause()
```

Only in a mission (`game.set_pause(true)` outside one is an error; `false` is always fine). The pause ends
by itself when the mission ends, when the mods reload, and (eased out) when the mod that asked for it
fails. One pause is shared by all mods: the last `game.set_pause(true)` sets its options. It multiplies
with `game.get_speed`, `game.set_hold` and the `game_speed` cheat. If the player opens the real pause menu
meanwhile, the game's own fade takes over until it closes. The sound is not slowed (the music keeps
playing, as wanted for the hold). How the game's pause works: `API\research\pause-menu\MOD-PAUSE.md`.
Code: `src/runtime/lua_play.cpp` (`ModPause`, `hle_PauseScreenFade`). Not tested in game yet.

### input.bind(name, keys, function)

Runs the function when a key or a controller combination is pressed in a mission.

```lua
input.bind("open_swap", { key = "Tab", pad = "back + dpdown", label = "Open the ship swap panel" },
           function() ... end)
```

`label` (optional) is the name the player sees in the launcher: every binding shows up under
Controls > MOD INPUTS as "<mod>: <label>", where the player can change or clear its keyboard and
controller combinations like Red Two's own hotkeys. What you pass is only the default: once the player
changes a binding, their choice wins (kept in `mod_inputs.txt` in the user folder beside settings.ini, also while the mod is off).
If you change a default in a new version of your mod, players who never touched it get the new one.

`editor = true` (optional) keeps the binding's keys working while the free camera (Ctrl+E) has the keyboard;
otherwise only F1-F12 get through then. Pick keys the free camera doesn't use (Ctrl + a letter other than E).
The spawn_test mod's Left Ctrl+Y uses it.

`key` and `pad` use SDL's names, several held together joined by `" + "`: keys such as `"Tab"`, `"F6"`,
`"Left Shift"`; controller buttons `a b x y back start leftshoulder rightshoulder leftstick rightstick
dpup dpdown dpleft dpright`, triggers `lefttrigger righttrigger`. Give either or both. The names
must be unique across mods. Back alone opens Red Two's menu and Back + RB / LB / X / Y / A / B / d-pad
left, right, up are Red Two's own hotkeys, so pick another combination. A larger combination wins over
a smaller one inside it (Back + d-pad down does not also press d-pad down).

### input.get_key(name)

`input.get_key(name)` -> the binding's keys and its controller buttons as two strings (`"End"`, `"Left Ctrl + D"`,
`"back + dpdown"`; `""` for none): the player's own choice from Controls > MOD INPUTS, else the mod's default. `nil` when
no binding has that name. For text that names the key really in use (2026-12-20; the level editor's REC box,
"PRESS END TO STOP", asks it for `level_editor_rec_flight`).

```lua
local key = input.get_key("open_swap")  -- "Tab", or what the player picked
```

### input.held(name) / input.mouse_held("middle") / input.pad_held(button)

`input.held(name)` is `true` while all of a binding's keys, or all of its controller buttons, are held down
(the player's own combination from the launcher counts). For hold-style inputs: bind with a function that does
nothing and ask every frame (`events.on("update")`). `input.mouse_held("middle")` is `true` while the middle mouse
button is held and the mouse flies the craft (left and right are pad buttons, A and B by default, so they are not
given). In Mouse aim the middle button no longer re-centres the aim (it still centres the virtual stick in Stick mode).
Added 2026-12-01 for `mods\wingman_command`, untested.

`input.pad_held(button)` is `true` while the game's controller (port 1) has that button down, whatever it came
from: a controller, the keyboard or the mouse buttons (left mouse = A by default). Buttons: `a b x y z l r start up
down left right`. It only reads; the game still gets the button (fire is A, so `input.pad_held("a")` = firing).

`input.stick()` returns `sx, sy, cx, cy`: port 1's main stick and C stick, -1..1 (right and up positive, a small
deadzone), from a controller or the keyboard's movement keys, before mouse flying adds the mouse. It only reads; the
game still gets the sticks. Added 2026-12-02 for the Hangar (walker.cpp), untested.

`input.wheel()` returns the mouse wheel's notches since the last call (+ up, - down), 0 when it didn't turn. It only
reads: whatever else uses the wheel still gets it. Added 2026-12-02 for the Hangar's zoom (lua_play.cpp), untested.

`input.key_held(name)` is `true` while that keyboard key is down (SDL key names: `"Left Shift"`, `"Left Ctrl"`, `"G"`;
an unknown name is an error). It only reads. Added 2026-12-08 for the level editor's Shift + click tagging (lua_play.cpp).

```lua
input.bind("my_hold", { key = "V", pad = "rightstick", label = "Hold to do it" }, function() end)
events.on("update", function(dt)
    if input.held("my_hold") or input.mouse_held("middle") then ... end
end)
```

### ui.window(name, def)

Shows a window of buttons over the game, in the look of Red Two's pre-flight check: a see-through
black panel with two cut corners and an orange edge, orange buttons in a grid. While it shows it has
the controller (d-pad or stick to move, A to choose, B to cancel), the keyboard (arrows, Enter or
Space, Esc or Backspace) and the mouse (hover, left click, right click cancels). One window at a
time; calling `ui.window` again with the same name changes it in place (the highlight stays).
It plays the game's menu sounds (the two the pause menu has in a mission): moving the highlight
(hover too), and choosing or cancelling.

```lua
ui.window("swap", {
    title = "SELECT CRAFT",
    status = "LOADING Y-WING...",      -- text under the title (optional; "\n" starts a new line, up to 12)
    busy = true,                        -- the buttons are off (B still runs on_cancel)
    columns = 3,
    anchor = "bottom_left",             -- bottom_right, top_left, top_right, center, left, right, top (centred, under any toolbar)
    corners = "preflight",              -- or "mirror" (top-right and bottom-left cut)
    style = "preflight",                -- or "hologram": blue, scanlines, flicker, folds out when it opens; or "elite": black with orange text, title and status centred
                                        -- or "dark": flat dark grey tool window, orange = on (2026-12-18; tabs and table rows below)
    size = 1,                           -- buttons and texts this many times bigger (0.5 - 3)
    density = "normal",                 -- "compact": short rows, small text, buttons as wide as their text, times the
                                        -- F1 "Editor GUI size" (75 - 150 %); for tools with many rows (the level editor). 2026-12-11, unbuilt
    min_rows = 0,                       -- the list's space is at least this many rows tall
    title_top = false,                  -- true: the title over the room at the top of the screen (the game's "SELECT MISSION" place); the window keeps below it
    hint = true,                        -- false: no "ENTER / CLICK  SELECT ..." line along the bottom; or
                                        -- { select = "START", back = "BACK" }: the short line for the input in use,
                                        -- "A  START      B  BACK" (pad) / "CLICK  START      RIGHT CLICK  BACK" (mouse);
                                        -- leave back out where B does nothing (2026-12-11, unbuilt). Player windows use
                                        -- it instead of a hard-coded "A START  B BACK" status
    input = "all",                      -- or "mouse": the window takes only the mouse (below)
    cutscene = false,                   -- true: stays up in movie cutscenes (see "Mod GUIs follow the HUD")
    draggable = nil,                    -- true / false: can / can't be dragged by its title; nil follows the F1 setting (below)
    items = {
        { text = "X-WING", info = "Fast all-round fighter.", on_select = function(n) end },  -- info: below
        { text = "HOTH", info = "Battle of Hoth", image = "sky:hoth" },   -- image: the info panel's picture
        { text = "SNOWSPEEDER", current = true },   -- drawn as "you have this"
        { text = "RUDI'S CAR", disabled = true },   -- greyed, can't be chosen
        { text = "CANCEL", cancel = true },         -- the same as B
        { text = "TITLE", field = "", max = 48, placeholder = "the name",   -- a text field (below)
          on_change = function(text, n) end },
        { text = "SUN %", slider = { min = 0, max = 100, step = 10, value = 100, unit = "%" },   -- a slider (below)
          on_change = function(value, n) end },
        { text = "STARS", heading = true },          -- a line of text over a group of rows (below)
    },
    on_select = function(n) end,        -- for items without their own (n: the item, from 1)
    on_cancel = function() end,         -- B / Esc / right click / a cancel item; without it the window closes
})
```

**Text fields** (`field`, added 2026-12-02, 🟡 untested): an item with `field = "<its text>"` is a
wide row: its `text` as the label, then a box with the field's text (`placeholder` shown dim while it is empty). Choosing
it (Enter, A, click) starts typing: letters, digits, space and punctuation (US keyboard), Backspace deletes, Enter or a
click elsewhere keeps the text and calls `on_change(text, n)`, Esc puts the old text back. `max` is the longest text
(default 48, up to 1000). While a field takes typing the hotkeys and `input.bind` keys stay quiet. A window with a field
has wide buttons (use `columns = 1`).

**Sliders** (`slider`, added 2026-12-05 for the level editor, the GUI design "numbers are sliders", 🟡 untested): an item
with `slider = { min, max, step, value, unit }` is a wide row: its `text` as the label, a track filled up to the value with
a knob, and the value (with `unit` after it, e.g. `"%"`, `" deg"`) on the right. Press anywhere on the row and drag: the
value follows the pointer along the track, snapped to `step` (0: no snapping; default 1), and `on_change(value, n)` runs
each frame it changes (one call per frame at most, with the newest value). The mouse stays the window's until the button
is let go (the free camera doesn't get the drag). With the pad or keys (not `input = "mouse"`) left / right move the
highlighted slider a step. `min` defaults to 0, `max` to 100 (more than `min`), `value` is kept between them. A window
with sliders or headings has wide rows (430). An item is a field or a slider, not both.

**Text colour** (`text_color = "#rrggbb"` or `0xRRGGBB`, added 2026-12-13, normal rebuild): the button's text in that
colour while it isn't lit or disabled (the Custom Missions list draws challenge maps orange). In the orange style (the
level editor's panels) such a button gets the darkened fill so the colour reads (2026-12-17: TRIGGERS' group colours).

**Dark look, tabs and tables** (`style = "dark"`, `tab`, `cells`, `header`, `widths`, `width`; added 2026-12-18 for the
level editor's OBJECTIVES & MEDALS window, normal rebuild, 🟡 untested). `style = "dark"`: a flat dark grey tool window with
rounded corners, thin grey lines, light text and orange for "on" (a lit button, the open tab, the pointer's row). Any
window can use these, in any style:
- `tab = true` on the window's **first** items: they are tabs at the right end of the title strip (the item with
  `current = true` is the open one, lit). A tab is an item like any other (`on_select`, `info`, `cancel = true` for an
  X that closes the window). A window needs at least one item that is not a tab.
- `cells = { "text", { text, color = "#rrggbb", badge = true | "outline", align = "left" | "center" }, ... }`: a
  **table row**, one cell per column (up to 16). The row is still one button (click: `on_select`); `current = true`
  draws it with an orange edge in the dark look. `badge`: a small tag (filled in the colour, or outlined). `text` may be
  left out: the first cell's text names the row.
- `header = true` with `cells`: the column names over a table (dim, small, not a button).
- window `widths = {0.4, 2, 1, ...}`: the columns' shares of a row's width (a cell past them gets 1). Rows with fewer
  cells use the first shares, so give such rows empty `""` cells to line up with the table.
- window `width = 640`: every row this wide (px at 1080p, times `size` / the editor GUI size). Without it a window with
  table rows has 860 wide rows (640 with `density = "compact"`).
- a `heading` may have `text_color` (e.g. red for "THE MISSION IS LOST WHEN").
An engine from before this refuses `style = "dark"` (the level editor's `ed.darkWindow` then falls back to the usual
look). Code: `gfx/menu.cpp` drawModWindow (dark, drawCells, tabs), `mod_ui.h` Item.tab/header/cells, WindowView.widths/width,
`lua_play.cpp` openWindow.

**Colour fields** (`colour = true` on a `field` item, added 2026-12-19, normal rebuild, untested): the field shows a swatch
filled with its `#rrggbb` (empty: the `placeholder` word, e.g. DEFAULT); choosing it opens a colour picker (hue wheel and
shade, RGB / hex, the last 8 colours picked) with OK, the placeholder's word as a button when it isn't a `#` colour, and
CANCEL / Esc. `on_change` gets `"#rrggbb"` from OK, `""` from the word button. The level editor's `ed.colour` rows use it.

**Checkboxes** (`check = true / false`, added 2026-12-19, normal rebuild, untested): an on / off row drawn as a box on
the left (ticked = on) with the text after it, in every style; a click is a normal choose (`on_select` flips the
setting and opens the window again). Not on fields, sliders, headings or table rows. `ui.toolbar` buttons take
`check` too (the level editor's right-click LANDED, HIDDEN FOR CUTSCENE ...). In the dark look sliders are orange on
a dark track and fields a dark box with an orange edge while typing. Code: `gfx/menu.cpp` drawCheckBox,
`mod_ui.h` Item.check / ToolButton.check, `lua_play.cpp`.

**Headings** (`heading = true`, added 2026-12-05): the item's `text` in gold with a thin line under it, over a group of
rows. It is not a button: never chosen, no tip, the pad skips it.

**List box** (`list = { title, status, items }`, added 2026-12-05, normal rebuild): a second box right under the
window, in the same look, with its own title and status line and one wide row per item (items as above: buttons,
`current`, `info` tips, ...). It moves with the window (anchor, drag), and when it doesn't fit under it, the wheel over
it scrolls its rows. Its items are numbered on from the window's own (`on_select` / `on_change` get those numbers).
`items` may be empty (a status like "NONE YET" then shows alone). The level editor's FLOCK and PATHS panels list their
flight groups and paths in it (the GUI design: "a separate window below ... scrolling").
`side = "right"` (2026-12-22, 🟡 untested) puts the box beside the window instead, at least as tall as it, and `width` is its
rows' width there (px at 1080p, 120 - 1200, default 420). Right from the window's last column goes into it, left comes back;
up and down stay inside each. Such a window has no info panel. `menus\multiplayer.lua` lists the open games in it.

**Info panel.** When any item has `info`, a second window stays up on the right of the list (it slides out as the
window opens; the two share the middle of the screen). It shows the highlighted item's name, its picture (only when
that item has an `image`) and its `info` text typing itself out; moving the highlight (hover, keys, pad) switches
it. It is only as big as what it shows (window standard, 2026-12-03): as tall as the name, picture and text
(never taller than the list), 380 wide, wider only in a window where some item has a picture. Added 2026-12-02,
sized to its content 2026-12-03 (🟡 untested).

**Tips instead (mouse-only windows).** A window with `input = "mouse"` (the level editor's panels) has no info panel and
stays at its anchor: resting the pointer on an item for half a second shows its `info` as a small note under the pointer,
with the item's `image` small (up to 256 x 160) at the top of the note. (2026-12-05: the big info boxes and windows
sliding to the middle; before, a mouse-only window with any picture still got the big panel.)

**Pictures** (`image`, added 2026-12-02 for the level editor's SKY panel, 🟡 untested): an item's picture fills the info
panel's picture space (kept in proportion). `"sky:<name>"` is that skybox's preview (`sky.list()` says which have one:
`preview = true`); `"model:<name>"` is that custom model's `Thumbnail` (model settings files; 2026-12-16); any other
value is a `.png` path inside your own mod's folder (`"assets/pictures/base.png"`). Paths
outside the mod's folder, `..` and other file types are refused. An item with only an `image` puts the panel up too.

`input = "mouse"` leaves the controller and keyboard to the game while the window shows: the craft
keeps flying, the mouse picks the buttons (the highlight follows the pointer, right click cancels).
Mouse flying is off while it shows. The cheats mod's panel uses it.

Up to 500 items. A list taller than the screen shows the rows that fit and scrolls: the highlight is always kept
in view, the mouse wheel over the window scrolls, and a bar on the right (with arrows) shows where you are. The window doesn't hold the game by itself: call `game.set_hold(true)` as well if you want
that. It closes when the mission ends.

A window hides (and gives the controls back to the game) during movie cutscenes unless it has `cutscene = true`,
and always while the game's pause menu is open or your craft is dying, dead, out of bounds or flying back in after
a respawn. It stays open meanwhile and shows again after. Unlike HUD panels it stays up while the mod pause fades the
HUD and while a swapped craft loads.

### Dragging windows and toolbars

Added 2026-12-03 , 🟡 untested. Every `ui.window` can be moved by holding its **title strip** (the part above the
buttons) and dragging; a `ui.toolbar` moves by its **frame** (anywhere on it that is not a button). Off by default:
F1 > GAMEPLAY > MODDING > **Drag mod GUIs by the title** turns it on for every mod GUI (settings.ini `gui_drag=1`).
A GUI's own `draggable = true` lets it be dragged even with the setting off; `draggable = false` never.

- A draggable GUI shows a grip (six dots: a window's at the right end of its title, a toolbar's in its top-left cut
  corner); they light up, with a gold line, while the pointer is on the grab area.
- The GUI stays on screen while dragged (a window with an info panel keeps the panel on screen too, and no longer slides
  to the middle). A click that doesn't move 4 px leaves it where it is.
- Where it is left is kept per mod and name (`<mod folder>/<name>`, its top-left corner as fractions of the screen) in
  `gui_positions.ini` in the user folder, so it opens there from then on, also after a restart. Windows that share a
  name share the spot (a tool's panels that are all one window share one spot).
- A **double click** on the grab area puts it back at its anchor; F1 > MODDING > Mod GUI spots **PUT ALL BACK** does it
  for every GUI.
- A dragged toolbar no longer counts as a top toolbar (an `anchor = "top"` window doesn't keep below it).
- During a drag the mouse is the GUI's (the free camera and the game don't get it) until the button is let go.

`ui.reset_position([name])` puts this mod's window or toolbar `name` back at its anchor (no name: all of this mod's).
Code: `gfx/menu.cpp` guiPlace / guiGrab, spots in `lua_play.cpp` (modui::position / setPosition / forgetPosition).

### Mod GUIs follow the HUD

Added 2026-12-01 (the rule, untested in game). Every mod GUI on the flight screen (HUD panels, the wingman lock
icon and prompt, ui.window) shows only while the player's own HUD does:

- **Hidden, no override:** paused, loading, front end; your craft destroyed, dead, out of bounds (turned back) or
  in the respawn fly-in (craft states 1, 2, 6, 8).
- **Hidden unless the GUI has `cutscene = true`:** movie cutscenes (the scene player's flag, wingman manager +0x10;
  craft states 3, 4, 5 docking and 7 cutscene).
- **Faded:** HUD panels and the lock icon fade with the HUD when `game.set_pause` fades it.
- **Windows close, not just hide** (2026-12-05, To DO 12-15 A): when the HUD goes for a movie cutscene (a window
  without `cutscene = true`) or for your craft dying / out of bounds / respawning, the open `ui.window` is cancelled
  as its CANCEL would be: its `on_cancel` runs (put `game.get_speed` back there), else it just closes. The game's own
  pause menu doesn't close it. While the HUD is gone a `game.set_hold` is let go, `input.bind` presses do nothing, and a
  mod's `game.get_speed` doesn't count (cutscenes and the death camera run at 1x); the speed counts again once the HUD is
  back.

| Function | What it does |
|---|---|
| `game.is_hud_shown()` | `true` while mod GUIs may show (a mod can stop its own logic, as `wingman_command` drops its lock) |
| `game.cutscene()` | `true` while a movie cutscene plays |

Changes are logged to `debug\lua.log` ("mod GUIs: hidden / cutscene only / shown", with the game and craft state).

### ui.close([name]) / ui.is_open([name])

Closes the window (only if it is `name`, when given). `ui.is_open()` tells whether one shows.
`ui.typing()` is `true` while a window's text field takes typing (added 2026-12-03): a mod that redraws its window on
a timer waits meanwhile, so the typing isn't lost (the stats panel does). With the free camera on, its keys stay off
while a field takes typing.

### ui.is_clean_view() / ui.set_clean_view(on)

The clean view (added 2026-12-17), a clean picture for recording: while it is on, nothing is drawn over the game:
- the game's HUD (radar, health, secondary weapon, targeting; it still updates);
- every overlay window: the level editor's toolbars, panels, menus, labels, selection boxes, path and player-start
  lines, the free camera's panel, the debug tools, the perf line, toasts, mod windows, toolbars and HUD panels;
- the mouse pointer (a drag or mouse look still locks it as before).

Cutscene letterboxes stay (the game's own, the wide-screen cinema bars and a custom cutscene's bars and text). The F1
settings menu opened over it shows as usual (and the pointer with it). It only hides the drawing: the game, a mod
window's keys and clicks, `game.is_hud_shown()` and secondary fire go on as before (a mod window you can't see still
takes its keys: close it first). Developer mode's **Clean view** hotkey (Scroll Lock, see Developer mode) switches it.
`ui.set_clean_view(on)` switches it from a mod (a cutscene tool before it plays, say); `ui.is_clean_view()` tells.

### ui.snapshot(file [, { width, height, done }])

The game's next frame without any GUI (as `level.thumbnail`), its middle at `width` x `height` (default 320 x 180),
written as a PNG inside the mod's own folder: `file` is a relative `.png` path, as `ui.window`'s `image`. `done(ok,
why)` runs once it is written. Returns `true`, or `false, why` (a picture is already being taken; not a path in the
mod's folder). The level editor's unit and object pictures use it (2026-12-06).

### ui.toolbar(name, def) / ui.close_toolbar([name]) / ui.is_toolbar_open(name)

Added 2026-12-02 for the level editor, 🟡 not tried in game yet. A strip of buttons along an edge of the screen, in
the pre-flight window's look (see-through black, cut corners, orange edge, orange buttons). Up to 8 toolbars at once,
beside the one `ui.window`. **Mouse only**: the keyboard and controllers stay with the game and the free camera, and
clicks on the toolbar don't reach the camera (outside it the camera keeps the mouse). Rest the pointer on a button
for `hint_delay` seconds and its `hint` fades in under it. Calling `ui.toolbar` again with the same name changes it
in place (rebuild it to light another button). Code: `src/runtime/lua_play.cpp`, drawn by `gfx/menu.cpp`
`drawModToolbars`. A window with `anchor = "top"` opens centred under the top toolbars.

```lua
ui.toolbar("editor", {
    anchor = "top",          -- top (default), bottom, top_left, top_right, bottom_left, bottom_right
    size = 1,                -- 0.5 - 3
    density = "normal",      -- "compact": a smaller bar (the level editor's), as ui.window density. 2026-12-11, unbuilt
    hint_delay = 0.6,        -- seconds on a button before its hint shows (0 - 5)
    cutscene = false,        -- true: stays up in movie cutscenes
    draggable = nil,         -- true / false: can / can't be dragged by its frame; nil follows the F1 setting
    at = nil,                -- {x, y} (fractions of the screen, 0..1): its top-left corner there instead of the anchor,
                             -- kept on screen, never dragged (a right-click menu at the pointer: camera.clicks)
    vertical = false,        -- true: the buttons in a column, all as wide as the widest; hints to their right
    style = "preflight",     -- "preflight" (orange buttons) or "elite": black buttons, orange text and edges
                             -- (lit: gold), as ui.window's elite look (the level editor's cutscene mode). 2026-12-16
    buttons = {              -- up to 24
        { text = "SAVE", hint = "Save this level", on_click = function(n) end },
        { text = "SKY", hint = "Pick the level's sky", gap = true, active = true },  -- gap: a group divider before it; active: lit
        { text = "LOAD", disabled = true },                                          -- greyed, can't be clicked
        { text = "OBJECTS 12", label = true, hint = "Objects placed" },              -- plain text, no box, never clicked
                                                                                     -- (a readout; 2026-12-11, unbuilt)
    },
    on_click = function(n) end,  -- for buttons without their own (n: the button, from 1)
})
```

Two or more bars with `anchor = "top"` stack: each sits under the ones opened before it (the level editor's play bar under
its top bar; 2026-12-05). To keep one under another, open it after (close it and open it again if the upper one was
closed meanwhile).

`ui.pointer()` gives the mouse pointer as `x, y`, fractions of the window (0..1; `-1, -1` before the mouse has moved).
`ui.pointer_over_gui()` gives `any, window`: the pointer is on a toolbar or the open window / on the window itself
(2026-12-19, normal rebuild). A toolbar button's `on_hover = fn(index, x0, y0, x1, y1)` is called once when the pointer rests on
it for 0.25 s with no mouse button down, unless it is disabled (no click sound); `x0 .. y1`: the button, fractions of the
screen (a submenu goes at `x1, y0`). The level editor's top bar opens its panels this way, and its right-click menu's
submenus (SCRIPTS > MOVES > ..., EXTRAS >) open beside their entries.
With `at` and `vertical = true` it opens a drop-down list under the button just clicked (the level editor's WAVES
list; 2026-12-13, normal rebuild, untested).

### ui.tray(name, def) / ui.close_tray([name]) / ui.is_tray_open([name]) / ui.get_tray_carry()

2026-12-24, 🟡 built, untested, not run. A wide box at the bottom centre of the screen: category tabs, a row of picture
cards that are clicked or dragged into the world, and small buttons at the right end. It stays open beside the one
`ui.window` and the toolbars; one tray at a time (another name replaces it). **Mouse only**: clicks and the wheel over it
don't reach the camera or the game. It hides when other mod GUIs do (the HUD rule, the pause menu, while the mouse steers
the camera). Call `ui.tray` again with the same name to change it (another tab's cards, a lit card). A fixed width (980 at
1080p, less on a 4:3 screen); more cards than fit scroll with the wheel or the arrows at the ends. Its size follows the
F1 "Editor GUI size". Code: `lua_play.cpp`, drawn by `gfx/mod_tray.cpp`.

```lua
ui.tray("cards", {
    tabs = {                              -- up to 8
        { text = "MISSION", hint = "..", active = true, on_click = function(n) end },   -- active: the one shown (orange)
        { text = "EVENTS", disabled = true },
    },
    cards = {                             -- up to 64
        { text = "DESTROY",               -- its name: over the card at once while the pointer is on it
          hint = "A goal: ..",            -- a longer note under the name, after a moment
          icon = "destroy",               -- a card symbol (as ui.window's item icon)
          image = "images/tie.png",       -- or a picture: a .png in the mod's folder, drawn in `color` (white on
                                          -- transparent, 360 x 500; other shapes are stretched)
          color = "#ff9a1f", caption = "x3",   -- its colour (default orange), small text at its foot
          active = false,                 -- lit: a pulsing gold edge
          disabled = false, gap = true,   -- greyed / a divider before it
          on_click = function(n) end,     -- pressed and let go on the spot
          on_drop = function(n) end },    -- dragged off and let go over the world (ui.pointer / camera.pick_at: where)
    },
    message = "Nothing here yet",         -- shown while there are no cards
    side_title = "ORDERS",                -- a small box of its own beside the tray (2026-12-24, built, not run) ..
    side_cards = { .. },                  -- .. with up to 8 more cards, as `cards`; it folds and hides with the tray
                                          -- (gap = true on one of them: a new row begins with it)
    buttons = { { text = "PLACED", hint = "..", active = false, disabled = false, on_click = function(n) end } },   -- up to 6
    collapsed = false,                    -- folded: only the tabs show
    on_collapse = function() end,         -- gives it a fold arrow; the mod calls ui.tray again with collapsed changed
    collapse_hint = "Fold it",
    cutscene = false,                     -- true: stays up in movie cutscenes
})
```

`ui.get_tray_carry()` gives `index, over_gui` while a card is dragged (nil when none; a side card: `#cards` + its number); `over_gui`: the pointer is over a mod
GUI, where letting go does nothing. `ui.pointer_over_gui()` counts the tray too. The level editor's cards use it
(`card_tray.lua`).

### ui.pick(def) / ui.close_pick() / ui.is_pick_open()

Added 2026-12-11 (the level editor's voice lines, sounds and songs). Since 2026-12-18 it is the **SOUND BROWSER**
("a new gui for the sound voice line selection"; confirmed in ModdedAPI, ported to api the same day), the same window the
mission / cutscene graph's VOICE, SOUND and MUSIC settings show:

- **Tabs** (`tabs`), orange when on. A tab is the game's own list (`kind = "voice"`, `"sound"` or `"music"` with no
  `items`: every playable voice line 1 - 3947 with its words, speaker and length from the subtitles mod's
  `text\en.lua` (no subtitles mod: every line by its number, "voice line 17", no words or length), every sound 1 -
  521 by name and category (built in: `game_constants.h` kSoundNames, made by `tools\gen_constants.py` from
  `debug\sounds.txt`: the hand-written names, then the sound catalog's, never-played ones as "unknown 0x1F3"), every song)
  or the mod's own `items`. The game lists are in every build, the clean one too: any mod can open the browser.
- **FIND** (words, speaker or number), a **SPEAKER** filter (a sound's category, a song's kind) and, on voice lines,
  a **MISSION** filter (the missions whose scripts and cutscenes play the line: `mods\subtitles\text\voice_levels.txt`,
  made from `API\research\sounds\VOICE-LINES.md`; wingman chatter is in no mission).
- **TYPE** (2026-12-23, untested): NORMAL / DEATH / FRIENDLY FIRE / TAKING DAMAGE buttons and a colored TYPE column on a
  list with tagged lines (the voice lines' `tag` in `text\en.lua`; a mod's own items take `tag = "DEATH"` and so on).
  FIND finds the type's name too. The subtitle editor sets a line's type (`type`, under the speaker) and filters by it.
- **ALL / FAVOURITES / RECENT**: a row's star keeps it in FAVOURITES; RECENT is what USE took last. Both are kept in
  the user folder's `sound_browser.ini` (`fav voice 2033`, `recent sound 481`), shared by every picker.
- Every row has a play / stop button, its number and its length; the row playing is lit orange. Under the list: the
  picked row's whole text, PLAY, STOP and USE.
- A click picks a row and plays it, a double click or USE takes it, CANCEL / its X / Esc closes it. On a game list with
  no `on_hear` the engine plays it itself (a voice line cuts the one playing; STOP stops it; a sound at full volume; a
  song fades in over 0.5 s).

One picker at a time (another `ui.pick` replaces it). Code: `lua_play.cpp` (`ui.pick`), drawn by `gfx/menu.cpp`
`drawModPicker` with `gfx/sound_browser.cpp` `browse` (`scene_graph.h`).

```lua
ui.pick{
    title = "VOICE LINES AND SOUNDS",
    status = "ON DEATH OF TIE #4",          -- a line under the title (optional)
    tabs = { { name = "VOICE", kind = "voice" }, { name = "SOUND", kind = "sound" } },
    tab = 1,                                 -- the tab it opens on (optional, 1 = the first)
    current = 1357,                          -- the id shown lit (optional; a tab may have its own `current`)
    on_pick = function(id, kind) end,        -- double click or USE: the picker closes, then this runs (kind: the tab's)
    on_hear = function(id, kind) end,        -- a click on a row (optional; see above for game lists)
    on_cancel = function() end,              -- (optional)
}
-- one list of the mod's own (no tabs): id, text, who (SPEAKER column and filter), secs (LENGTH)
ui.pick{ title = "SOUND", items = { { id = "hoth_battle", text = "HOTH BATTLE", who = "LOOP" } }, on_pick = function(id) end }
-- one game list
ui.pick{ title = "SONG", kind = "music", current = "DOGFIGHT_ACTION", on_pick = function(name) end }  -- (id: the music name)
```

`ui.close_toolbar(name)` closes it (no name: every toolbar of this mod); `ui.is_toolbar_open(name)` tells whether it is
up. Toolbars hide like windows (pause menu, dying, cutscenes unless `cutscene = true`; see "Mod GUIs follow the HUD")
and close when the mission ends, on Ctrl+R and when their mod fails. A click plays the select sound.

---

## Camera

The camera API (`src/runtime/camera_api.h`, added 2026-11-30 as the "free camera", split out 2026-12-13): anything
can take the game's view over through it, in a mission, with or without a player craft. While it has the view it parks
the player (frozen, no damage; hidden if asked), can pause the world, knows the mouse pointer's ray, and keeps the
scene cameras (shots) and the marks below. `camera.editor(true)` turns it on (the name is kept for the mods that use
it), `camera.editor(false)` gives the view back. Code: `src/runtime/lua_camera.cpp`.

### Free camera

The free camera (`src/runtime/free_cam.h`) is the controller built on it: Blender's viewport controls. Ctrl+E in a
mission turns it on while the `freecam` mod is on (mods\freecam: without it Ctrl+E does nothing; its MODS > Mod
settings set parking, hiding and smoothing). The keys are the player's: the launcher's Controls > FREE CAM rebinds
them (saved in settings.ini as `freecam_key_<name>`; before 2026-12-13 in `editor_keys.txt` in the user folder, read
once and renamed). Middle drag orbits, Shift + middle pans, the wheel or Ctrl + middle zooms (no limit: it moves the
camera forward once it reaches the orbit point), Alt + left drag orbits too; Numpad 1 / 3 / 7 front / right / top
(Ctrl: the other side), 4 / 6 / 8 / 2 orbit 15 degrees, 9 the other side (the number row works the same). F flies
(W A S D, Q / E down / up, mouse look, Shift faster, Alt slower, wheel = speed; F or a left click keeps the spot, a
right click or Esc goes back). N shows a panel on the right (state, switches, speeds, the keys in use), Space pauses
the world, `[` / `]` change the smoothing, Numpad . frames the selected object (else the craft), Home goes back to
the game's camera, T is the top view over the pointer, Shift + C the map's middle, Esc leaves a scene camera's view
or deselects. The player's START key (Enter by default) still opens the pause menu.

Mod windows with `input = "mouse"` (like `spawn_test`) leave the free camera on: outside the window the mouse still
orbits, pans and zooms, and flying keeps the keyboard.


Positions are game world units (y is up). Angles are degrees: `yaw` 0 looks along +z and 90 along
+x, `pitch` is up positive. `fov` is the vertical field of view in degrees (0 = the game's own).
A camera is a table `{x, y, z, yaw, pitch, fov}`; when you pass one, missing fields keep their value.

| Function | Does |
| --- | --- |
| `camera.editor()` / `camera.editor(on)` | Is the camera API's view on / turn it on or off (it takes the game's camera through the camera rig, below; no player craft needed). The free camera's controls work while it is on |
| `camera.get_toggle_key()` / `camera.set_toggle_key(on)` | Whether the toggle key (Ctrl+E) may turn it on. Off by default and after every mod reload; the `freecam` mod turns it on. The key always turns the camera off. `camera.editor(true)` works either way. |
| `camera.view()` | Where the camera is now |
| `camera.set_view(t)` | Move it there (before it is on, or while it is on but has not taken the game's camera yet, as when a level has just opened: it starts there; 2026-12-17) |
| `camera.shots()` | The scene cameras, a list |
| `camera.add_shot(t)` | Add one, returns its number |
| `camera.set_shot(n, t)` / `camera.remove_shot(n)` | Change / remove scene camera n (true, or false if there's no such camera) |
| `camera.active_shot()` / `camera.active_shot(n)` | The active one's number (0 none) / pick one |
| `camera.look_through()` / `camera.look_through(on)` | Looking through the active scene camera |
| `camera.get_freeze_player()` / `camera.set_freeze_player(on)` | While the camera is on, the player's craft is parked: frozen in place and takes no damage, so the world can run around it (default on; the game still sees the craft's own state) |
| `camera.get_hide_player()` / `camera.set_hide_player(on)` | While parked, the player's craft is not drawn (default off) |
| `camera.get_selected()` / `camera.set_selected(addr)` | The selected object (its address, as the debug overlay shows it; nil none) / select one (nil deselects). The free camera's orbit circles it, the wheel zooms toward it, Numpad . frames it. The level editor selects on click |
| `camera.get_selection()` / `camera.set_selection({addr, ...})` | (2026-12-19, multi-selection) The selected objects, `camera.get_selected()` first (`{}` none) / select these, the first one the panels' one (`{}` or nil: none). In the editor Shift + click adds / takes one and a left drag over empty ground boxes them in (Shift: adds); G / R / S, a drag and the panel's Delete take them all (turned / sized around the first one), the right-click menu has DELETE (n), Ctrl+C / Ctrl+V copy and paste them all, one undo step each. `camera.set_selected` starts a new selection of one. Untested |
| `camera.take_edits()` / `camera.set_transform(id, {x, y, z, m})` / `camera.is_grabbing()` | (2026-12-19, the level editor's undo) `take_edits`: the level edits since the last call, oldest first, once each: `{kind = "move" \| "rotate" \| "scale", id, before = {x, y, z, m}, after = {x, y, z, m}}` for a kept G / R / S or gizmo drag, `{kind = "add", id}` for an object the level editor placed (spawn list, paste), `{kind = "delete", id, json}` for the editor's Delete (`json`: the object as a save writes it). `id`: its placed id (`world.spawned`'s `id`); `m`: its nine row numbers (its size in them). Only while a custom level is edited (no flight, no PLAY SCENE), only placed objects. `set_transform`: puts placed object `id` there / turns and sizes it to `m` next frame, as the editor's move does (a flight group moves whole); either may be left out; `true`, or `false` and why. `is_grabbing`: true while a move / turn / size is under way. Untested |
| `camera.set_grid([on [, height]])` -> on, height | The height grid: a see-through blue grid; on without a height = at the camera's height now. While on, the level editor's moves and new objects keep to its height. No arguments: just reads it |
| `camera.grid_point()` | `{x, y, z}` where the mouse pointer meets the height grid, or nil (grid off, or the pointer looks away from it) |
| `camera.clicks()` | `{left, right, x, y}`: how many left / right clicks the free camera has had in the world (counts that only go up; clicks on its panels, on mod GUIs and ones a level editor tool used don't count) and where the last right click was (`x`, `y`: fractions of the screen, 0..1). With the level editor a right click picks what is under it first, as a left click does. Watch `right` change to open a menu there (`ui.toolbar` `at`). Added 2026-12-09 |
| `camera.marks(list)` | Dots and lines drawn in the world while the camera is on (or a hangar bay is open), under the GUIs: each `{x, y, z [, x2, y2, z2] [, color] [, size] [, text]}`; with `x2` (and `y2`, `z2`, else the same as `y`, `z`) a line to there, else a dot with `text` beside it. `color` `"#rrggbb"` or `{r, g, b [, a]}` (0-255, default white), `size` 1. Each call replaces the last list; `nil` or `{}` clears it. One list for all mods. Added 2026-12-09 |
| `camera.set_boxes(t)` | The level editor's object boxes: `t = { ["%02X"] = box, ["%02X-<model>"] = box, ... }` (a class, or a class and one of its models, lower case), `box = {x1, y1, z1, x2, y2, z2}` from the object's origin along its own right / up / forward, unscaled. While the editor camera is on, an object with a box (its class and model first, then its class) is drawn and click-picked by it, scaled with S; one without (or whose box is over 3 x or under a third of its model's size, ignored as a bad one) by its model's own box from the disc, else its bounding sphere (the panel's Box size doesn't change it). Each call replaces the last set; `nil` or `{}` clears them. Returns how many were taken. The level editor sends `catalog.json`'s boxes at load (api build only: `edit_tools.cpp`). Added 2026-12-18, research `API\research\editor-lists\catalog-editor-boxes` |
| `camera.locked()` / `camera.lock(addr)` | The object the camera is locked behind, turning with it (nil none) / lock behind it (nil lets go). Middle drag circles it, the wheel zooms |
| `camera.free_cam()` | True while flying (F, WASD) is on. The level editor hides its open panel (and EDIT STATS) then |
| `camera.get_smoothing()` / `camera.set_smoothing(secs)` | How long the camera eases after input, 0 to 5 s (`[` and `]`) |
| `camera.set_pause_world(on)` | Space's world pause (only while the camera is on) |
| `camera.get_game_keys()` / `camera.set_game_keys(on)` | While on, the keyboard stays the game's with the camera on: the player flies their craft with it, and the mouse still orbits, pans and zooms (Ctrl+E still turns the camera off; the free camera's keys such as F and N don't work then). Off after every mod reload. Added 2026-12-01 |
| `camera.top_view()` | Straight down from the camera's height, over the ground under the pointer (key T). Added 2026-12-01 |
| `camera.map_center()` | Back to the map's middle, orbiting it from a raised angle with the whole map in view (Shift+C). Added 2026-12-01 |
| `camera.frame(addr)` | Fit an object in view, backing off for big ships (nil: the player's craft). Added 2026-12-01 |
| `camera.map_bounds()` | `{x, y, z, half, top}`: the map's middle, half its larger x/z size and its high objects' y. Levels don't store bounds yet, so it comes from where the tracked objects are (the farthest tenth left out). Added 2026-12-01 |
| `camera.orbit(t)` / `camera.orbit(nil)` | Orbit mode: the camera circles a fixed point `t = {x, y, z, dist, min, max, yaw, pitch, smooth}` (missing fields keep what is set; it glides there from where it is). Every drag (middle, or Alt + left) turns round the point, nothing pans; Ctrl + drag and the wheel zoom between `min` and `max`; the angles and the distance ease over `smooth` seconds (default 0.35), so a spin glides along the circle. `yaw` / `pitch`: the way the camera looks, degrees. `nil` lets go; turning the camera off ends it too. `camera.orbiting()` says whether it is on. Added 2026-12-09 for the Ship Editor |
| `camera.floor(x, y, z)` | The y of what stands under the point: the ground, or what the collision ray down from there hits (a hangar floor). Worked out in the camera's next frame: `nil, "waiting"` until then (ask again with the same numbers), then the y, or `nil, "nothing below"`. Needs a mission. Added 2026-12-09 |

```lua
-- a fixed shot of the player's start, looked through
local n = camera.add_shot{ x = 0, y = 120, z = -400, yaw = 180, pitch = -10, fov = 45 }
camera.active_shot(n)
camera.look_through(true)
```

In a custom level the scene cameras are the scenes of the [cutscene](#cutscenes) being edited: each shot is one
scene, saved with the level (`cutscenes\cutscene_NN.json`) and made again when it loads.

### The camera rig: taking the game's camera

Added 2026-12-01 (phase 1 of the camera and player decoupling plan),
untested. A mod (or the free camera) can take the game's camera itself, with or without a player craft. The camera
then shows a fixed view of yours: the game draws, culls and places sounds from it as one of its own cameras. The
game's own camera changes (cockpit toggle, death camera, out of bounds, cutscenes) wait while you hold it; when you let
go, the last one the game asked for blends back in, or the player's chase view if it asked for none. If the editor
camera and a mod both hold it, the last to take it is shown. Code: `src/runtime/camera_rig.cpp`, notes
`API\research\camera\CAMERA.md`.

| Function | Does |
| --- | --- |
| `camera.free([t])` | Take the camera (if not already) and put it at `t = {x, y, z, yaw, pitch, fov}`; missing fields keep where it is. Call it again each frame to move it |
| `camera.release()` | Give it back (the mod's hold also ends on Ctrl+R) |
| `camera.owner()` | `"game"`, `"editor"` or `"lua"`: who shows the camera now |
| `camera.get()` | `{x, y, z, yaw, pitch, fov}` of the camera as drawn now, whoever holds it (nil outside a mission) |
| `camera.release_blend()` / `camera.release_blend(secs)` | How long the game's view blends back in on release (0 to 5 s, default 0.5; 0 = cut) |
| `camera.held_kind()` | The view kind the game asked for while you held the camera (nil: none) |
| `camera.zoom(fov [, secs = 1 [, ease = true]])` | (2026-12-14) The lens: zoom to `fov` (vertical degrees, 1 - 120) over `secs`, eased in and out (`ease = false`: even). The zoom is even on screen (it moves in tan(fov / 2)). Holds until changed. Works on any view the rig shows (`camera.free`, the editor camera, a custom cutscene); the game's own views (the player's chase camera) are not changed |
| `camera.zoom_fit(object [, share = 0.4 [, secs = 1 [, ease]]])` | (2026-12-14) Zoom so `object` (handle / address) fills `share` (0.05 - 1) of the screen's height, kept framed as it (or the camera) moves; its size is its model's box (`world.hull_points`' geometry), unknown: as if 15 across. It doesn't turn the camera: point it with `camera.free` (or a cutscene's target). If the object goes the zoom holds. `true`, or `false, why` |
| `camera.zoom_reset([secs = 1 [, ease]])` | (2026-12-14) Back to the view's own fov; the lens lets go when it is there |
| `camera.handheld(amount [, secs = 0.5])` | (2026-12-14) A movie camera's hand-held sway over the shown view: slow layered drift on its turn, tilt and roll plus a little on its place. `amount` 0 (off) - 3, 1 = a steady hand; reached over `secs`. Zoomed in it sways a little more on screen (a long lens). Ctrl+R (a mod reload) turns the lens off |
| `camera.lens()` | `{fov, handheld}`: the lens's zoom now (`nil`: none) and its sway amount |
| `camera.fov_kick(fov [, secs = 1])` | (2026-12-15) Unlike the lens, works on whatever view is shown, the player's own chase and cockpit views too: the FOV jumps to `fov` (vertical degrees, 20 - 150; the game's is about 60) and eases back to the view's own over `secs` (eased in and out). `fov` 0: off at once. Used by `fx.hyperspace_exit`. Ctrl+R turns it off |

```lua
-- orbit a point slowly, then give the camera back after 10 s
local a, t0 = 0, timer.time()
events.on("update", function(dt)
    if timer.time() - t0 > 10 then camera.release() return end
    a = a + dt * 20
    local r = 300
    camera.free{ x = math.sin(math.rad(a)) * r, y = 120, z = math.cos(math.rad(a)) * r, yaw = a + 180, pitch = -15 }
end)
```

---

## Cutscenes

Added 2026-12-07 (step 1 of the cutscene editor, `API\research\cutscene-editor\CUTSCENE-EDITOR.md`), untested. A
custom level's own cutscenes: any number of **cutscenes**, or none, each an ordered list of **scenes** (camera cuts).
For example cutscene 1 "entering level" = scenes 1, 2, 3; cutscene 2 "mid-battle" = scene 1; cutscene 3 "victory" =
scenes 1, 2. A cutscene keeps its number for good: deleting cutscene 2 leaves 1 and 3, and the next one made is 4.
Scenes are numbered 1, 2, ... inside their cutscene; deleting one moves the later ones up. In the level editor's
CUTSCENE mode the scenes of the cutscene being edited (`cutscene.edit`) are the free camera's scene cameras
(ADD SHOT; `camera.shots`). Code: `src/runtime/cutscene.cpp`.

Playing a cutscene: the game's camera shows each scene's camera in turn (camera rig holder `"scene"`); the picture
fades in from black over `fade_in`, the scene's clock runs for `length` on game time (`game.get_speed` slows it), it fades
out over `fade_out`, stays black for `gap` (none after the last), then the next scene. **B** or **START** on the pad
(their keys on the keyboard) or **Esc** skips the rest. Meanwhile your craft is frozen, hidden and takes no damage, the
HUD and the mod GUIs are hidden (`ui.window`s with the HUD rule), and letterbox bars are drawn when the scene asks for
them. After it the chase camera comes back and every `world.set_puppet` is let go.

**At level start** (2026-12-07, as the game's own levels play their intro scene from their script, op A1E, before
you fly): when a custom level starts for real play (a `"mode": "play"` level, a custom mission, the editor's REAL PLAY:
`level.play{real = true}`), its cutscenes with `entrance = true` (the CUTSCENE panel's PLAY AT LEVEL START) play first,
in number order, while your craft is held; then the game's own fly-in (the craft respawns at its respawn point and the
fly-in camera runs, PlayerRespawn? 7FC45144; ended after 10 s if it never ends by itself), then you have control. B
skips the cutscenes. TEST FLIGHT plays none and has no fly-in; edit mode never. Scripts can still play any cutscene at
any time. The mouse-aim cursor is hidden and the mouse steers nothing while a cutscene plays.

**Puppets** (2026-12-07). A scene can have **puppets**: placed objects (`world.spawn`, the editor's placed
objects) that it moves. Each has a **start** pose (where it was when it was made a puppet), and may have a **track**
(poses on the scene's clock) and, for an AT-ST / AT-PT, a **head** track (its head's yaw / pitch): recorded by the
editor's old RECORD, which is gone (2026-12-08); tracks in saved scenes still play. Everything else runs as usual
while a scene plays (the editor wakes the placed objects: `editor.play_scene`). While the scene plays, a puppet with a
track follows it (interpolated; before the first key / after the last: those): a walker is placed each frame and its
own update runs at the track's ground speed with its recorded head (legs walk at that pace, stand when still;
`walker.cpp` script), anything else is held as a `world.set_puppet` at its pose. A puppet with no track starts the scene at
its start and then runs as everything else does (its moves are the scene graph's events). A skip puts the tracked
puppets at their end poses. At the cutscene's end puppets are let go. A puppet is named by its **placed-object id**
(`world.spawned`'s `id`): 1, 2, ... in the order the level placed its objects, from 1 again each mission, the same when
the editor makes an object again (STOP, STOP SCENE, a START reset). Objects destroyed in the scene: their puppet is
skipped.

**Length and trim** (2026-12-08: no RECORD; "have 10 second pre-set already, and a +10s button"). A new scene is
10 s long. `cutscene.trim(n [, s])` cuts a scene that runs on more than 5 s after its last content to that content's
end + 5 s (the fade out sits in those 5 s): its content is its events (a bar's end; a riding SPAWN's ride at its
speed), its tracks, and a target riding its path at a speed (one fitted to the scene, speed 0, fills it). It never
makes a scene longer, and a scene with no events keeps its length. The level editor trims on PLAY THIS / PLAY ALL (the
scenes played) and on SAVE (every cutscene).

**Music**: a scene with a song starts it from its beginning, even when that song already plays. When the cutscene ends
or is skipped after a scene played a song, the level's own music (level.json `music`) starts again from its beginning
(silence if it has none); after only `"none"` scenes it resumes where it was paused; `"keep"` changes nothing. Each
change logs a `cutscene: music ...` line.

A cutscene (the table `cutscene.get` gives; `cutscene.new` / `cutscene.set` take `name` and `entrance`):

| Field | Is |
| --- | --- |
| `n` | Its number (read only) |
| `name` | `""` or a name of up to 32 letters (not only digits); `cutscene.play("victory")` finds it, any case |
| `entrance` | `true`: plays when the level starts for real play, before you take control (default `false`) |
| `scenes` | Its scenes in order, each a table as below (read only here: change them with `cutscene.set_scene`) |

A scene (`cutscene.add_scene` / `cutscene.set_scene` take these):

| Field | Is |
| --- | --- |
| `s` | Its number in the cutscene, from 1 (read only) |
| `length` | Seconds, 0.5 - 600 (default 10; `cutscene.trim` above) |
| `fade_in`, `fade_out` | Seconds of fade from / to black, 0 - 10 (default 0.5) |
| `gap` | Seconds of black after it, before the next scene (none after the last), 0 - 10 (default 0) |
| `music` | `"keep"` (default: what plays goes on), `"none"` (the music pauses), or a music name (`music.name(song)`: it starts with the scene, cut in, unless it already plays; after the cutscene it plays on until a MUSIC trigger zone or a script sets another song, 2026-12-10) |
| `letterbox` | `true` (default): black bars top and bottom |
| `handheld` | (2026-12-14) 0 - 3 (default 0, off): the whole scene's camera sways as if held by hand (1 = a steady hand); the graph's HANDHELD bars add to it. The level editor: SCENE panel > CAMERA > HANDHELD. On the scene's clock, so PLAY, RENDER, the scrub and the mini camera show the same sway (the roll part only while playing). Saved as `"handheld"` |
| `pilots` | (2026-12-21) list of placed ids and flight group names (default `{}`): while this scene shows, their hi-detail models have the pilot in the cockpit ([Hi-detail ships](#hi-detail-ships-hangar-models-in-cutscenes)). The graph: left-click a ship's row > PILOT IN COCKPIT. Set the whole list (`{}` = none). Saved as `"pilots"` |
| `world` | `"run"` (default) or `"freeze"`: the world all but stops (as the free camera's Space) while the camera looks |
| `start` | `"continue"` (default) or `"reset"`: the level editor's placed objects go back where they were placed first (`editor.stop_scene`; only while the editor's PLAY scene runs, else ignored with a log line) |
| `camera` | `{x, y, z, yaw, pitch, roll, fov}` (roll is kept but not shown yet). With a camera track (the old RECORD's) this is where it starts |
| `puppets` | How many puppets it has (read only: `cutscene.puppets`) |
| `camera_moves` | `true` when it has a camera track (read only) |
| `target` | The camera's TARGET (2026-12-07), `nil` none: `{x, y, z, path, speed, follow, follow_object}`. With one the camera keeps its place (or its track) and always looks at it, roll level. It stands at `x, y, z`; or rides the spline path `path` from its start on the scene's clock (`speed` world units a second; 0 = the whole path over the scene's length, eased in and out): a smooth tilt or pan with the camera in one spot; or is the placed object `follow` (its placed id; `follow_object` the object now). Setting it: `true` (on, 300 ahead of the camera), `false` (off), `"here"` (on, where the editor's view looks: the ground its line meets, else 300 ahead; next frame), or a table of the fields to change (`x`, `y`, `z`, `path` (`""` none), `speed`, `follow` = a world.spawn handle or `false`; `on = false` turns it off). Scrub, PLAY THIS / ALL, skip and the mini camera all use it. In the editor it is a blue box with an X and a dashed line from its camera; a left drag moves one that stands (right click / Esc: back). Saved in the scene as `"target": {pos, path, speed, follow}`. Timed moves: `cutscene.events` type `"target_move"`. Added 2026-12-07, unbuilt. |

| Function | Does |
| --- | --- |
| `cutscene.play(n or name)` | Plays every scene of that cutscene, in order. `true`, or `false, why` (`"no such cutscene"`, `"it has no scenes"`, `"a cutscene is playing (cutscene.stop first)"`) |
| `cutscene.play(n, { stand_in = id, stands_for = {id, ...} })` | (2026-12-23) Placed object `stand_in` plays the part of the first of `stands_for` the cutscene shows (its puppet, moves, events, camera target); nothing changes when the cutscene shows `stand_in` itself or none of the others. The cutscene is as it was once it is over. A PROTECT card's FAIL CUTSCENE uses it |
| `cutscene.play_scene(n or name, s)` | Plays scene `s` of that cutscene alone |
| `cutscene.stop()` | Ends it now (as a skip). `false` when none plays |
| `cutscene.playing()` | `true` while a cutscene plays (or is about to, this frame) |
| `cutscene.release(object)` | (2026-12-18, BUGS-AND-FIXES 2.167) The playing cutscene lets go of this placed object (a `world.spawn` handle / address) until it ends: none of its row's events (MOVE, FREEZE, FIRE, ...) work on it any more, it is no puppet, and its own path rides on. `true`, or `false, why` (no cutscene playing, not a placed object). The level scripts' drop_cargo.lua takes a lander whose MOVE runs along its drop path |
| `cutscene.holds(object)` | `true` while the playing cutscene works on this placed object (an event of its row names it, not released) |
| `cutscene.current()` | `n, s`: the cutscene and its scene showing now, or `nil` (also in a gap) |
| `cutscene.time()` | Seconds into the scene showing (its clock), or `nil` |
| `cutscene.at(seconds, fn)` | Calls `fn(time)` when the scene showing reaches `seconds` on its clock (dropped if it ends first). `true`, or `false, why` |
| `cutscene.entrance()` | The numbers of the cutscenes that play at level start, in order |
| `cutscene.list()` | Every cutscene's table, in number order |
| `cutscene.get(n or name)` | One cutscene's table, or `nil` |
| `cutscene.new([{name, entrance}])` | A new cutscene with no scenes. `n`, or `nil, why` |
| `cutscene.set(n or name, {name, entrance})` | Changes the fields given. `true`, or `false, why` (nothing changes then) |
| `cutscene.remove(n or name)` | Deletes a cutscene and its scenes (its file goes at the next save). `true`, or `false, why` |
| `cutscene.edit([n or name])` | The cutscene the level editor works on (its scenes are the scene cameras); with `n`, picks it. Its number, or `nil` |
| `cutscene.add_scene(n or name [, settings])` | A new scene at the end, its camera where the free camera looks from (else the camera now). `s`, or `nil, why` |
| `cutscene.set_scene(n or name, s, settings)` | Changes the scene's fields given. `true`, or `false, why` |
| `cutscene.remove_scene(n or name, s)` | Deletes that scene; the later ones move up one. `true`, or `false, why` |
| `cutscene.puppet(n or name, s, object [, on])` | `object` (a handle or address of a placed object) becomes one of scene `s`'s puppets, its start the pose it has now (again: the start moves there, the track stays); `on = false`: no longer. `object` a flight group's name (`group.*`, 2026-12-08): the group is in the scene: its GROUP row shows in the GRAPH and while the scene plays its controller holds the pose it has now (its members on their spots) until a MOVE of its own; saved in the scene as `"groups": [{name, pos, rot}]`. `true`, or `false, why` (`"not a placed object (world.spawn)"`, ...) |
| `cutscene.puppets(n or name, s)` | `{ {id, object, moves}, ... }`: `object` its address now (`nil` when it isn't there), `moves` it has a track; a flight group in the scene: `{group = name}` |
| `cutscene.trim(n or name [, s])` | Trims cutscene `n`'s scenes (or only scene `s`) as above: `{ {s, length}, ... }`, the scenes trimmed (empty: none), or `nil` (no such cutscene / scene, or one is playing). `cutscene.record`, `cutscene.stop_record`, `cutscene.recording` and the `record_end` event are gone (2026-12-08) |
| `cutscene.record_flight{ id = placed id \| object = handle, craft, cut, scene, stop_key }` | **REC FLIGHT** (2026-12-18, plan "Cutscene flight recording" R1, built, untested in game): a take of a placed ship's part of a scene, flown by the player. Only in a custom level's edit mode, no cutscene or PLAY SCENE running. `cut` / `scene` (optional): the scene (default: the edited cutscene's active scene). `craft` (optional): the craft flown (a `crafts.list` id / craft name or number, or a variant id such as `"tie_bomber"`); default: the ship's own kind (X / Y / A / B-wing, snowspeeder, cloud car, Falcon, TIE fighter, TIE Advanced (Vader's TIE), shuttle, T-16, Slave I, Naboo; the TIE Bomber and TIE Interceptor: the `tie_bomber` / `tie_interceptor` craft variants on the TIE fighter, their own models). A test flight starts with the level's craft swapped to it (put back after), the craft is put at the ship's exact pose (place and turn, its respawn point there) and the ship is removed from the play; 3-2-1 on screen with the craft held (frozen, shown); then the scene plays from 0 as PLAY THIS (its other puppets' tracks, MOVEs, events, spawns, TEXT) around the player: the chase camera, no letterbox or fades, the player's controls (mouse flight too), no damage, no mission graph. Every game frame (60 a second) the craft's pose is a sample `[t, x, y, z, qx, qy, qz, qw]` on the scene's clock; a blinking red REC, the clock and "PRESS <stop_key> TO STOP" (`stop_key` optional, default `"End"`) show at the bottom middle (2026-12-20; was top left). It ends on `cutscene.stop_recording()` (the editor's End / REC FLIGHT), the scene's end, the test flight stopping, or a crash (the craft dying or made again: what came before it is kept). The player's fire is recorded too (2026-12-18): A held = one FIRE bar (`how` lasers, 6 a second: the ship's own guns when the scene plays), each B press = one FIRE torpedo (the secondary; a bomber's bombs play as torpedoes); they are ordinary FIRE events on the ship's row marked `take = true` (the file's `"take": true`): they slide with its track, fire only inside its trimmed span, and the next take of that ship or `cutscene.undo_take` replaces them. During the countdown the world is held (as the free camera's Space) and no AI gun fires. Then the samples become the ship's puppet track in that scene (created if it had none, `start` = the first sample; a track it had is kept for `cutscene.undo_take`; full rate kept, the file's `"puppets"` format), the play stops (the placed objects made again as before it), and the editor camera and its selection come back. `true`, or `false, why` |
| `cutscene.stop_recording()` | Ends the take running (on the next frame; what it recorded is kept). `true` if one ran |
| `cutscene.is_recording()` | `true` from `record_flight` until its take ends (its start, countdown and recording) |
| `cutscene.undo_take(id)` | The puppet the last take of placed id `id` (or a handle / address of it) replaced comes back (none before it: the take's puppet goes). Once a take; forgotten when the level ends. `true`, or `false, why` |
| `cutscene.trim_take(id, start_s, end_s [, n, s])` | TRIM (2026-12-18): `start_s` / `end_s` seconds cut off the start / end of placed id's recorded track in that scene (default: the edited cutscene's active scene). Its samples stay (`0, 0`: all of it again); at least 0.1 s stays shown. A trimmed track's puppet holds the pose at the trimmed start until it, and at the trimmed end after it (scrub, PLAY THIS, the mini camera and the scene's trim all go by the trimmed span). Saved as `"trim_start"` / `"trim_end"` on the puppet in the scene file. The editor's GRAPH: a take's bar's edges drag to trim (the cut-off seconds stay faint behind it), its middle slides it (the trimmed start no earlier than 0). `true`, or `false, why` |
| `cutscene.set_take(id, {path, turn, roll, speed, roll_mode, max_bank} [, n, s])` | R2 SMOOTHING (2026-12-18) of placed id `id`'s take (its recorded track) in cutscene `n` scene `s` (default: the edited cutscene's active scene), non-destructive: the samples stay. `path`, `turn` (heading and pitch), `roll`, `speed` (its pace along the same path): 0-100, centred filters with no lag over up to +-1.5 s at 100; `roll_mode` `"recorded"` (default), `"auto"` (banked into its turns, up to `max_bank` degrees, 5-90, default 45) or `"mix"` (half way). All 0 and `"recorded"` = off: played exactly as recorded. The trimmed span's first and last poses stay put; FIRE events keep their times. Fields left out keep their values. Played the same in the scrub, PLAY THIS, the mission and RENDER; saved on the puppet as `"smooth": {...}`. In the graph: right-click a take's bar (the SMOOTH panel, with grey / orange lines in the world). Returns `ok, err`.
| `cutscene.take(id [, n, s])` | Placed id `id`'s take settings there: `{path, turn, roll, speed, roll_mode, max_bank, from, to, samples}` (`from` / `to`: its trimmed span in seconds), or nil (no recorded track).
| `cutscene.set_key(id, t [, {pos, rot, ease}] [, n, s])` | KEYFRAMES (2026-12-20): a key at `t` seconds on placed id `id`'s timeline in cutscene `n` scene `s` (default: the edited cutscene's active scene). Its pose: where the object stands now, or `pos` `{x, y, z}` / `rot` (a quaternion `{x, y, z, w}`) where given. `ease` (how it goes on to the next key): `"smooth"` (default: a curve through the keys, eased in at the first and out at the last), `"linear"` or `"hold"` (stays, then jumps). A key within 1 ms of `t` is replaced. Two modes (`cutscene.set_keys_mode`): REPLACE: keys win over the object's take and its MOVEs from its first key to its last (outside that span the take / MOVE plays; with neither it holds its first / last key). ON PATH (`"add"`): each key is an offset from where its take / MOVE / group path / spot puts it then (a turn about its own axes, a shift along its right / up / forward), eased in from none 0.5 s before the first key and back out 0.5 s after the last, so it rides its path; `set_key` gives the pose in the world as ever and the offset is worked out from where it stands at `t`. The first key picks ON PATH when a take or MOVE moves the object in that scene, else REPLACE. Saved on the puppet as `"keys": [{t, pos, rot, ease}]`; played the same in the scrub, PLAY THIS, the mission and RENDER. In the graph: the ANIMATION (KEYED) bar and its KEYFRAMES panel. Returns `ok, err`.
| `cutscene.remove_key(id [, t] [, n, s])` | The key at `t` (within 1 ms) of placed id `id` goes; no `t`: all its keys. Returns `ok, err` (`"no key there"`).
| `cutscene.keys(id [, n, s])` | Placed id `id`'s keys there, by time: `{{t, pos = {x, y, z}, rot = {x, y, z, w}, ease}, ..., mode = "add" / "replace"}` (ON PATH keys: offsets, pos along its right / up / forward; empty: none), or nil (no such scene).
| `cutscene.set_keys_mode(id, mode [, n, s])` | Placed id `id`'s keys there: `"add"` (ON PATH offsets) or `"replace"`. The keys' numbers stay and are read the new way (the editor's ON PATH / REPLACE toggles turn them so the object stays put). Saved as `"keys_mode"` (a file without it: `"replace"`). Returns `ok, err`.
| `cutscene.copy_keys(from, to [, {relative = true}] [, n, s])` | Placed id `from`'s keys (and their mode) become placed id `to`'s in that scene (its own keys replaced). ON PATH keys go over as they are (offsets on `to`'s own path). `relative` (default): the whole animation moved and turned so it starts where `to` stands now; `false`: the same places exactly. (Across scenes: read `cutscene.keys` in one and `set_key` them in the other.) Returns `ok, err`.
| `cutscene.events(n, s)` | The scene graph's events of scene `s` (2026-12-07; the editor's GRAPH): `{ {i, t, type, id, object, path, speed, dur, at, at_object, how, rate}, ... }` in the order they were made (`i` its place, from 1), or `nil` (no such scene). `type`: `"move"` (follow the spline path `path` from its start at `speed` world units a second, 0 = its own: a ground unit's walk speed, else 200; for `dur` seconds; 2026-12-10: the graph's SPEED is typed or stepped (- / + by 1, Ctrl by 10) and a new SPEED makes `dur` the path's time at it), `"fire"` (every AI gun of it fires `rate` shots a second for `dur` seconds, straight ahead or at `at`), `"boom"` (`how` `"explode"` / `"crash"`), `"wake"` (its AI on: awake and let go), `"freeze"` (asleep), `"show"`, `"hide"` (not drawn; it still flies, collides and fires), `"freeze_hide"` (both at once: not in the scene yet), `"hyperspace"` (2026-12-10, HYPERSPACE IN, as Ison Corridor's intro brings in its transports: before `t` the object is hidden and parked 100,000 units behind its nose; it crosses that in 1/12 s, then eases from 600 a second to a stop on the spot where it stood when the scene started (where it was placed) by `t + dur` (default 1), and is let go there; a MOVE starting after it takes over), `"remove"` (2026-12-10: in a real mission the object is gone for good from `t` (despawned); in the editor it is only hidden until the cutscene ends, so the level keeps it: a placed copy used only in a cutscene), `"spin"` (2026-12-10: over `dur` the object turns about its own axes by `flip` (nose over), `roll` (about its nose) and `turn` (about its up) degrees, each -1440..1440 (a new one: flip 180), all at once as one tumble about the axis they make together, eased; on top of its MOVE or HYPERSPACE IN, or where it stands; it stays turned after. The first SPIN's `degrees` + `how` `"flip"` / `"roll"` / `"turn"` still read, as that one axis; saved as `flip` / `roll` / `turn`), `"voice"` (2026-12-10, the graph's TEXT row > VOICE: the game's voice line `line` (its script id 1 - 3947, as `voice.play`) is queued at `t`, as a mission script's "voice N": it waits for the lines before it; its settings list every line with its words and speaker from the subtitles mod's `text\en.lua` (FIND narrows it), TEST plays it now, ADD ITS WORDS AS A SUBTITLE adds a TEXT bar for its length; no `id` / `object`), `"sound"` (2026-12-10, TEXT row > SOUND: the game's sound effect `line` (0 - 521, as `sfx.play`) at `volume` (0 - 127, default 64) at `t`, heard as the menus' sounds (not from a place); its list is the SOUND BROWSER's (all 521 sounds); TEST plays it now). A skip plays neither. Special units (2026-12-07, through `ai.land` / `ai.takeoff` / `ai.land_wings` / `ai.drop_cargo` / `ai.flyby_drop`, run as the level editor's): `"land"` (at the end of `path`, facing along it, else right below it; `dur` default 4), `"takeoff"` (`dur` 3), `"wings"` (`how` `"up"` = landing pose / `"down"` = flight), `"drop"` (`how` `"land"`: `ai.drop_cargo`, `dur` 14; `"flyby"`: `ai.flyby_drop` over the end of `path`, needed, `dur` 10); a flight group's fighters each side by side. From its start a LAND / TAKE OFF / DROP owns the unit's movement (an earlier MOVE or its recorded track stops). They run in real time; a LAND fits its bar (`ai.land` `within = dur`: the curve, then the descent with the gear / wings folding in its last 35%, 2026-12-08) and sets down on what stands there (a landing platform too; 2026-12-08 20:14: also a placed prop's own model box, for props brought from another level whose collision the rays don't see), or on `height` (a LAND's / DROP CARGO's SET HEIGHT in its settings: the world y of what it sets down on; saved as `"height"`, none = found there; `cutscene.set_event` takes `height = y`, `false` back to found); the scrub shows them (2026-12-08: the same steps as playing from where the unit is at the event's start, wings / gear too; a fly-by drop isn't shown); a skip lands / takes off at once (a skipped drop only lands, no cargo). `"target_move"` (2026-12-07; the scene graph's TARGET row, needs the scene's camera `target`): the target rides `path` from its start to its end over `dur` seconds (default 3) from `t`, `ease` true (default: eased in and out) / false (even); no `id` / `object`. Before the first one the target sits at its path's start, between and after them where the last one left it; several are allowed, each its own path. A scene with any of them doesn't use the target's whole-scene `path` / `speed`. Saved as `{t, type = "target_move", dur, path, ease}`. (2026-12-14) A TARGET MOVE can go onto an object instead of along a path: `at` (a placed object: handle, or `at_id`; NEW EVENT > TARGET MOVE (onto an object), or its settings' MOVES: ONTO AN OBJECT): over `dur` the target glides from where it was to that object, then rides with it; the last one started wins. The scene camera and a CHASE or CAM PATH looking at the target turn with it, while a CHASE still flies with its own object (target on ship 1, CHASE with ship 1 looking AT THE TARGET, then a TARGET MOVE onto ship 2: the view swings to ship 2). `cutscene.events` gives `at` / `at_object` for it instead of `path`; `at = false` turns it back into a path move. Saved as `{t, type = "target_move", dur, at, ease}`. `"spawn"` (2026-12-07: a unit made at `t`, also mid-game; `unit` its class, `count` a fighter's flight group size 1-12, at `x, y, z` facing `yaw`, or at the start of `path` (`ride` true: it rides it at `speed`); `after` `"remove"` (default: gone at the cutscene's end) / `"stay"` (the game runs it); its `id` is its own placed id (above 0x40000000), for the events of its row). `"text"` (an overlay over `dur` seconds: `text` (line breaks allowed), `speaker`, `place` `"bottom"` / `"middle"` / `"top"`, `size` (1.2), `colour` / `speaker_colour` `"#rrggbb"`, `fade` seconds; the subtitles' look, inside the letterbox). `"cut"` (`shot`: from `t` the view is that scene's camera, its own target / track / fov, this scene's clock). `"shake"` (`strength` degrees over `dur`, `how` `"even"` / `"fade"`; 2026-12-14: `how` `"handheld"` = a HANDHELD bar: a movie camera's slow sway instead of a quake, `strength` its amount 0.1 - 3 (1 = a steady hand, default), `dur` default 5, eased in and out over 0.5 s at its ends, added to the scene's `handheld`; the graph's NEW EVENT > CAMERA > HANDHELD). `"zoom"` (2026-12-14; the CAMERA row, NEW EVENT > CAMERA > ZOOM): over `dur` (default 2) the camera's fov goes from where it was to `fov` (vertical degrees, 3 - 120), or with `fit` (0.05 - 1) to the fov that makes `at` (a placed object: handle, or `at_id`; none: the scene's TARGET FOLLOW object) fill that share of the screen's height, kept framed as it moves (its size: its model's box); neither = ZOOM BACK to the scene camera's own fov. `ease` (default true). The last one started wins, each starts where the one before left it, after its end it holds. It only changes the fov: what the camera looks at stays its own (a CHASE with `look = "target"` and the TARGET following ship 2 flies with ship 1 and zooms on ship 2). A `fit` zoom also takes `turn` = true / false (2026-12-14; TURN TO IT, the ZOOM bar's checkbox, on for a new FIT in the graph): the camera keeps its place (a CHASE still rides along) but swings over to the fitted object over the bar, eased as the zoom, and stays on it as it moves; a later ZOOM BACK turns it back to its own look (so a CHASE looking at its ship can turn to the zoom's target and back). Saved as `{t, type = "zoom", dur, fov | fit, at, turn, ease}`. The camera moving (2026-12-08, CAMERA row;
the last one started by `t` moves whichever scene camera shows, a CUT's too; before the first the camera stands at its
shot, after a bar's end it holds where the bar left it; scrub, PLAY, the mini camera): `"cam_path"` (the camera rides
`path` start to end over `dur` (default 5), `ease` (default true), `look` `"target"` (default: at the scene's target;
none: ahead) / `"ahead"` (along the path)); `"cam_chase"` (the camera flies with `follow` (a placed object: handle,
or `follow_id`) or `follow_group` (a flight group controller's name) for `dur` (default 5) at `offset = {x, y, z}`
(right, up, forward of it; not given: where the editor's view is when it is added, from it), `smooth` 0..1 (0.3: how
far its place lags while playing), `look` `"object"` (default: at it) / `"target"` / `"ahead"` (the way it faces); a
flight group's first fighter; a controller on its MOVE's path; read back with `follow_object`). Saved as
`{t, type = "cam_path", dur, path, ease, look}` / `{t, type = "cam_chase", dur, follow | follow_group, offset, smooth,
look}`. A MOVE or FIRE starting shows a hidden object, and wakes one a `"freeze_hide"` parked. `id` / `at`: placed-object ids; `object` / `at_object` the objects now (nil: gone). A flight group is one object: all its fighters (a MOVE flies them in a V). A **flight group controller** (`group.*`, 2026-12-08) has its own GROUP row: `group` its name (instead of `id`; the file saves the name too), FIRE `at_group`. Its `"move"` takes the controller along `path` (speed 0: 200) and its members follow it as in play (STRICT / LOOSE, GROUND), the scrub puts them on their spots (STRICT); its other events work on every member. A member's own MOVE has that member for the MOVE's time only; a WAKE, BOOM, LAND, TAKE OFF or DROP (its own or its group's) lets it go of its group until the cutscene ends, a FREEZE puts it back. After a cutscene played in the editor the controllers it moved go back where they stood. They play on the scene's clock in PLAY and REAL PLAY; a skip settles the rest (no shots). Saved with the scene (`"events"`) |
| `cutscene.add_event(n, s, def)` | Adds an event: `def = {type, object (a handle / address; or id; or group: a flight group's name), t, path, speed, dur, rate, at (an object; or at_id, or at_group), how, flip, roll, turn (spin), line, volume (voice / sound)}`. A MOVE with no `dur`: its path's time at its speed (a loop: 10 s). Returns `i`, or `nil, why` (no such path, not a placed object, 256 events at most) |
| `cutscene.set_event(n, s, i, def)` / `cutscene.remove_event(n, s, i)` | Changes the fields given (`t, path, speed, dur, rate, at` (`false`: straight ahead), `how`) / removes it (the later ones move up one). `true`, or `false, why` |
| `cutscene.mission_time()` | The mission graph's clock: seconds since the player got control (cutscenes and pauses not counted), or `nil` before that / when nothing is played. Also `nil` for a whole TEST FLIGHT, REAL PLAY or mission on a map without mission events (the editor's PLAY always has it): a script needs a clock of its own there. Added 2026-12-10, untested |
| `cutscene.preview_mission()` | (2026-12-23) After `editor.play_scene()`: the mission graph runs in the level editor's PLAY too, from 0 s (MISSION START, the timed events, ON DAMAGE ...), with no craft. WIN, LOSE and PLAY CUTSCENE are only told, not done. Ends with `editor.stop_scene()`, a test flight or the level's end; laser bolts in flight go. While it runs `camera.set_pause_world(true)` (and Space) stops the world, the clock and the sound, not only slows them. `true`, or `false, why` |
| `cutscene.is_preview()` | `on, paused`: that PLAY runs, and it is paused |
| `cutscene.set_sequence(n [, count [, cutscene]])` / `cutscene.get_sequence()` | (2026-12-22, untested) A mission in parts ([Sequences](#sequences-custom-missions-in-parts)): the mission graph is in sequence `n` of `count`. Playing: the timelines of the sequence before stop (their later events never go off, their TEXTs go), and sequence `n`'s SEQ n START timeline begins at 0 s once the player has control (a cutscene over). Editing: the graph shows only `n`'s timelines. `cutscene`: the one a REAL PLAY that starts at `n` (2 and up) begins with instead of the PLAY AT LEVEL START ones (0 none). `mission_time` counts on through all sequences. MISSION START's events go off in sequence 1 only (mission.json `"every_sequence": true`: in every one); SEQ n START's are `"on_sequence_start": [{seq, events}]`; any other timeline's `"seq": n` makes it run in that sequence only, none = in every one. Get: `n, count`. The level scripts call it (core.sequences `S.graph`) |
| `cutscene.drop_sequence(n)` | (2026-12-22, untested) Sequence `n` was deleted: its START timeline goes (`n` 1: the next one's becomes MISSION START), its other timelines go to the one before, the later sequences' move down one |
| `cutscene.mission_cues(id)` | The mission graph's ON DAMAGE / ON FRIENDLY FIRE timelines watching placed object `id` (0: ON FRIENDLY FIRE on any friendly): `{ {cue, when = "damage" | "death" | "friendly", health, again, events = { {i, t, type, line, volume, text, action, options}, ... } }, ... }` (`action`, `options`: an ACTION event's, 2026-12-17). Added 2026-12-11, untested |
| `cutscene.add_mission_event{id, when, health, again, kind, line, volume, action, options}` | Puts a VOICE (`kind = "voice"`, line 1-3947), SOUND (`"sound"`, 0-521, `volume` 0-127), PLAY CUTSCENE (`"cutscene"`, `cutscene` = its number; added 2026-12-11), the mission's end (`"win"` / `"lose"`) or an ACTION (`"action"`, `action` = a name from `cutscene.set_actions`, `options` its `k=v, ...` line; on object `id`, or with no object (ON WAVE DESTROYED) only a `world` action, which sits on the TEXT row; added 2026-12-17) on the timeline of placed object `id` for `when` = `"damage"` (at `health` % 1-99, default 50), `"death"` or `"friendly"` (ON FRIENDLY FIRE, `again` seconds, 0 once; id 0 = any friendly), made if there is none, after the last VOICE / SOUND already on it. The same timelines the graph's WHEN menu makes (cutscenes\mission.json, saved by SAVE). Returns `true` / `false, why`. Added 2026-12-11, untested |
| `cutscene.remove_mission_event(cue, i)` | Takes event `i` off timeline `cue` (numbers from `mission_cues`); a timeline left empty goes too. Added 2026-12-11, untested |
| (`add_mission_event`, 2026-12-23) | Also takes `t` (seconds after the timeline starts; none: after its last VOICE / SOUND) and `kind = "text"` (`text`, `place`, `dur`, `size`, `colour`, `speaker`) / `"music"` (`song`, `fade`), filled as `cutscene.add_event`'s. `mission_cues` gives those fields back, and `name` for a CALL / SEND WAVE |
| `cutscene.set_mission_event(cue, i, def)` | Changes the fields given of event `i` on timeline `cue` (numbers from `mission_cues`): `t`, `text`, `place`, `dur`, `song`, `fade`, `line`, `volume`, `action`, `options` ... as `set_event` does for a scene's. `true`, or `false, why`. Added 2026-12-23 |
| `cutscene.get_mission_timeline(cue)` / `cutscene.set_mission_timeline(cue, text)` | Timeline `cue`'s events as text (JSON, as mission.json keeps them; `nil`: no such timeline) / replaces its events with such a text's (`nil` or no events: the timeline goes, the later ones' numbers move down). For undo, and to carry a timeline to another moment. `true`, or `false, why`. Added 2026-12-23 |
| `cutscene.wave_destroyed(n)` | ATTACK wave `n` is shot down (scripts\attack.lua calls it when every flight group with an ATTACK script of that WAVE is gone): the mission graph's ON WAVE n DESTROYED timelines go off, once a play. Also `mission_cues(id, wave)` lists that wave's timelines (`when = "wave"`, `wave`), and `add_mission_event{when = "wave", wave = n, ...}` adds to one (no id needed); mission.json `"on_wave_destroyed": [{wave, events}]`. Added 2026-12-11, untested |
| `cutscene.objective_lost(card, n)` | (2026-12-23) `n` ships of objective card `card` (its `key` in core.objectives) are gone: the mission graph's ON OBJECTIVE LOST timelines of that card for 1 to `n` go off, once a play each. scripts\objectives.lua counts them and calls it. Timelines: mission.json `"on_objective_lost": [{card, lost, events}]`; `add_mission_event{when = "lost", card, lost = n, seq = 0, kind ...}` (`kind = "none"`: only the timeline), `mission_cues(card, n, "lost")`, `mission_timelines()` gives `when = "lost"`, `card`, `lost` |
| `cutscene.set_loss_cards({ {key, name}, ... })` | Those cards' names, for the mission graph's own words (flow.lua sends them) |
| `cutscene.challenge_wave(n, at [, info])` | (2026-12-18, thread "Add challenge wave events to the graph editor"; unbuilt, untested) A challenge map's wave `n` (the SURVIVAL WAVE zones' WAVE number) started (`at` `"start"`: WAVE n shown, its enemies sent) or ended (`"end"`: every enemy of it down, or skipped with the developer key). `leveleditor\scripts\challenge.lua` calls it; a mod only needs it for a challenge of its own. Each (wave, at) goes off once a play: the mission graph's **ON CHALLENGE WAVE n START / END** timelines start, and every mod's `events.on("challenge_wave_start")` / `("challenge_wave_end")` gets `(n, index, total, how)`. `info` `{index, total, how}`: `index` the run's wave count (1 = the first wave sent), `total` the run's waves, `how` (start: `"final"` for the last wave, else `""`; end: `"cleared"` / `"skipped"`). `true`, or `false` and why (`"already went off this play"`). Timelines: `mission_cues(0, n, "challenge")` lists that wave's (`when = "challenge_start"` / `"challenge_end"`, `wave`); `add_mission_event{when = "challenge_start" / "challenge_end", wave = n, kind = ..., ...}` adds to one; mission.json `"on_challenge_wave": [{wave, at = "start" / "end", events}]`. In the MISSION graph: WHEN > + ADD ON CHALLENGE WAVE START / END (pick the wave, 1-10); they hold the same events as the other timelines (ACTION, WAKE / FREEZE, BOOM / REMOVE, SHOW / HIDE, CALL, VOICE, TEXT, WIN / LOSE...). After the LAST wave's end the run ends 4 s later (the award screen), so keep that timeline short |
| (ON DAMAGE, mission graph) | No Lua call (2026-12-10, "scripts for onHit damage ... at 50% health, play a voice line"): the mission graph's title line has WHEN: MISSION START (its own timeline) or an ON DAMAGE timeline, made with + ON DAMAGE OF <the selected placed object>, set to 75 / 50 / 25 / 10 % HEALTH or DESTROYED (DELETE removes it). Its 0 s is the moment that object's health (a flight group: its fighters' together; 100 % = what it had when the mission clock started) first drops to it, or it is destroyed / gone (not by the graph's REMOVE), once a play; its events (the mission graph's kinds) go off from then on the mission clock (paused as it is). Saved in `cutscenes\mission.json` `"on_damage": [{id, health, events}]` (`health` 0: destroyed). Log lines `mission graph ... ON DAMAGE of #N`. Added 2026-12-10, unbuilt |
| (OBJECTIVE, mission graph) | MISSION row > OBJECTIVE > 1 - 5 (2026-12-11): at its time that pause screen objective gets its WORDS (empty: they stay) and SHOWN / DONE / HIDDEN (as `level.set_objective`). Works in MISSION START and the ON DAMAGE / ON WAVE timelines. Saved as `{t, type = "objective", objective = n, text, how = "shown" | "done" | "hidden"}`. Added 2026-12-11 |
| (CALL, mission graph) | Added from the graph's **+** row: right-click > NEW EVENT > SPAWN > HIDDEN (PLACED) > a name (it lands on the MISSION row; only objects set HIDDEN FOR CUTSCENE are listed). Its settings: WHICH picks the name of placed objects HIDDEN FOR CUTSCENE (they appear where placed and ride their paths), or NAME takes any name (2026-12-15). At its time both happen: those objects come and `events.on("mission_call", name)` fires, so a level script can react to a name of its own. A train's path name sets that train off (again: it stops; leveleditor\scripts\train.lua). Saved as `{t, type = "call", call = name}` |
| (ACTION, both graphs) | (2026-12-15) NEW EVENT > ACTION on an object's row (a scene graph or the mission graph): an action script of `core.actions` ([Action scripts](#action-scripts-coreactions)) runs on the row's object at its time (a GROUP row: on each member). The menu lists what `cutscene.set_actions` gave (`leveleditor\scripts\cutscene_actions.lua` gives `core.actions`' list); one that takes a second object (targeted fire, barrage) lists the other rows as AT. Its settings: ACTION, AT (NONE or a row), OPTIONS (`key=value, key=value`: numbers, `true` / `false`, three numbers `x y z` = a point, else text; empty: the action's defaults, shown under it). At its time `events.on("cutscene_action", fn(object, action, target, options))` goes off (`target` 0: none; `options` the line as typed); cutscene_actions.lua parses the line, sets `target` and calls `actions.run`. A skip runs the `world` ones (2026-12-17: the weather, which stays) and gives the others as `cutscene_action_skip` (2026-12-18: their lasting end, `actions.settle`: a blown-up Star Destroyer stays gone); scrubbing runs none. A skip over a START reset scene (editor PLAY or a real play) makes the placed objects again as that scene would, then settles only the scenes from the last reset one on. A `world` action (`cutscene.set_actions`) goes off once with `object` 0, whatever its row holds then (also when that object is hidden or gone). `cutscene.events` gives `action`, `options`, `at`, `at_object`; `cutscene.add_event` / `set_event` take `action = name`, `options = "..."`, `at`. Saved as `{t, type = "action", id, action, options, at}` |
| (SEND WAVE, mission graph) | The mission graph's MISSION row > SEND WAVE > a WAVE trigger zone (2026-12-10): at its time the wave is sent (`events.on("send_wave", name)`). Saved as `{t, type = "wave", wave = name}`. Added 2026-12-10, unbuilt |


Events (`events.on`): `"cutscene_start"` (fn(n)), `"scene_start"` (fn(n, s)), `"scene_end"` (fn(n, s)),
`"cutscene_end"` (fn(n, skipped): `skipped` is `true` when B / START / Esc or `cutscene.stop` ended it). When the entrance cutscenes play one after another, each gets its own start and end.
`"send_wave"` (fn(name), 2026-12-10): the mission graph's SEND WAVE went off for WAVE zone `name` (the level scripts' wave.lua sends it).
`"mission_call"` (fn(name), 2026-12-15): the mission graph's CALL went off with `name` (the level scripts' train.lua starts / stops the train on the path of that name).
`"cutscene_action"` (fn(object, action, target, options), 2026-12-15): an ACTION event's time came, once per object of its row (`object` its game handle, `target` its AT object's or 0, `options` its OPTIONS line); `leveleditor\scripts\cutscene_actions.lua` runs it through `core.actions`. `"cutscene_action_skip"` (same args, 2026-12-18): a skip passed that ACTION; cutscene_actions.lua calls `actions.settle` (its lasting end at once).
`"cutscene_move"` (fn(object, path, speed), 2026-12-18): a MOVE event's time came, once per object of its row (not a GROUP row; `object` its game handle), before the MOVE moves it: a handler may take the object with `cutscene.release(object)`. The level scripts' drop_cargo.lua: a lander's MOVE on its own drop path sets its DROP off. Cutscene DROP CARGO / FLY-BY DROP events are retired (gone from SPECIAL; a saved one does nothing).
`"challenge_wave_start"` (fn(n, index, total, how), 2026-12-18): a challenge map's wave `n` started (`how` `"final"` on the last one); `"challenge_wave_end"` (fn(n, index, total, how)): it ended, `how` `"cleared"` or `"skipped"`, before WAVE COMPLETED! and the bonus (see `cutscene.challenge_wave`).

`"mission_preview"` (fn(what, n), 2026-12-23): the editor's PLAY with the mission graph on (`cutscene.preview_mission`): `"start"` (its clock is at 0), `"stop"` (a script puts back what its events changed, as on `level_stop`), `"cutscene"` (the graph would play cutscene `n` now).

```lua
CUTSCENE_FAIL = 2
if objectiveDied then cutscene.play(CUTSCENE_FAIL) end

events.on("scene_start", function(n, s)
    if n == 1 and s == 2 then
        local tie = world.pick()               -- any object; a game handle works too
        world.set_puppet(tie)
        cutscene.at(1.5, function() world.destroy(tie) end)
    end
end)
```

**The files.** `level.save` (the editor's SAVE) writes one file per cutscene in a `cutscenes\` folder next to the
level's `level.json`: `cutscenes\cutscene_01.json`, `cutscene_02.json`, ... (the file name carries its number);
deleted cutscenes' files go. They are read when the level starts, before `level_start`. `level.json` is not touched.
Fields the game doesn't know are kept as the file had them (room for later steps). A scene's puppets are
`"puppets": [ {"id": 3, "start": [x, y, z, qx, qy, qz, qw], "track": [[t, x, y, z, qx, qy, qz, qw], ...], "head": [[t,
yaw, pitch], ...]}, ... ]` (the turn a unit quaternion; t seconds on the scene's clock; `head` only for a walker driven
while the old RECORD ran) and its camera's moves `"camera_track": [[t, x, y, z, yaw, pitch,
fov], ...]`; neither is written when empty. Step 1's first files (one
`scene_NN.json` per scene) are read as one cutscene (number 1, or the next free one), and the next SAVE writes it as a
cutscene file and removes the `scene_NN.json` files.

```json
{
  "cutscene": 1, "name": "entering level", "entrance": true,
  "scenes": [
    { "length": 6, "fade_in": 0.5, "fade_out": 0.5, "gap": 0, "music": "keep", "letterbox": true, "world": "run",
      "start": "continue", "camera": { "x": 120, "y": 80, "z": -400, "yaw": 30, "pitch": -10, "roll": 0, "fov": 55 } },
    { "length": 4, "fade_in": 0, "fade_out": 1, "gap": 0.5, "music": "keep", "letterbox": true, "world": "run",
      "start": "continue", "camera": { "x": 0, "y": 40, "z": 0, "yaw": 180, "pitch": 0, "roll": 0, "fov": 0 } }
  ]
}
```

### Hi-detail ships (hangar models in cutscenes)

The game's own scenes film ships with their **hangar models** (`plCraft/<craft>_ha`, 2-5x the detail of the flight
models), which is why their close-ups look detailed. Ours do the same now, on their own: while a cutscene plays
(PLAY, PLAY THIS / ALL, real play) or the editor's mini cam draws (scrub, preview, render), every ship that has a hangar
model is drawn with it, and with its own model again afterwards. Only the drawing changes: the object, its AI, path,
guns and puppet track are the same. Crafts with a hangar model: `xwing`, `ywing`, `awing`, `bwing`, `tie` (the TIE
fighter), `vader`, `falcon`, `slave`, `snowspeeder`, `shuttle`, `nsf`. Others (TIE interceptor, bomber, cloud car, ...)
keep their model. The packs (about 1 MB each) load in custom levels (any level in mode `"always"`) when the first ship
of that craft is made, so they are ready before a scene starts; they go with the level. S-foils show as the hangar
model has them (not the ship's own wing state yet). Swapped ships draw no self-shadow and no model glows for now.
(hi_detail.cpp, hooks on ModelDraw 7FC11DDC / ModelInstDraw 7FC134DC / ModelCreate 7FC10390 / LevelUnload 7FC0284C;
confirmed in the testing build 2026-12-16, ported 2026-12-16)

| Function | What it does |
|---|---|
| `cutscene.set_hi_detail(mode)` | `"scenes"` (default: while a cutscene plays), `"always"` (every ship, now, in any level: the hi_detail_test mod's Z key), `"off"`. -> true, or false and why |
| `cutscene.get_hi_detail()` | -> `"scenes"`, `"always"` or `"off"` |
| `cutscene.set_hi_detail_fit(craft, scale [, x, y, z])` | The craft's hangar model drawn scaled by `scale` (0.01 - 100) and moved by x, y, z (model space: x right, y up, z nose; within 1000) to sit exactly on the flight model. `scale` 1 and no offset: as it is. -> true, or false and why |
| `cutscene.set_hi_detail_map(model, craft \| false)` | Which hangar model stands in for a game model name (`false`: none), for models made from now on. Names are guessed (the log, tag `hidetail`, lists every model name and its guess once). -> true, or false and why |
| `cutscene.get_hi_detail_info()` | -> `{ mode, crafts = { [craft] = { state = "ready" \| "loading" \| "failed" \| "not used", why, scale, x, y, z } }, pilot = "ready" \| "loading" \| "failed" \| "not used", pilot_why, all_pilots, crew, crew_wingmen, crew_ships, crew_ready, hangar_draws, pilot_draws }` (`crew_ships`: you and your wingmen with a hangar model this frame; `crew_ready`: those drawn with it now; `hangar_draws` / `pilot_draws`: hangar models and pilots drawn in the last frame, all passes) |
| `cutscene.set_hi_detail_crew(on [, wingmen = true])` | (2026-12-21, from ModdedAPI) Your craft, and your wingmen (the game's two and the extra ones) when `wingmen`, draw their hangar models **all the time**: live play, any level, whatever the mode; only their crafts' packs load. The other ships keep the mode's rules. A crew ship's cockpit gets its pilot. While a ship's wings / S-foils are open it shows its flight model (the hangar models stand folded). The `hi_poly_ships` mod uses it |
| `cutscene.get_hi_detail_crew()` | -> `on, wingmen` |
| `cutscene.set_hi_detail_pilots(all)` | `true`: every hi-detail ship with a seat gets the pilot in its cockpit (a test: with `set_hi_detail("always")`, no scene needed). `false` (default): only the ships a scene names (its `pilots`, the graph's PILOT IN COCKPIT) and the crew |
| `cutscene.get_hi_detail_pilots()` | -> `true` / `false` |

**The pilot** (2026-12-21; research `API\research\cutscene-pilot\CUTSCENE-PILOT.md`): the hangar models have empty
cockpits. As the game's own scenes do, a separate pilot (model `PilotPlayer`, pack `plCraft/pilot_ha`, loaded once a
craft with a seat is in the level) is drawn on the hangar model's seat node right after the ship. Seats: X-wing, Y-wing,
A-wing, B-wing, Falcon, snowspeeder (pilot and gunner; only with a hangar model that isn't the "calamari" one, which
the game's snowspeeder pack has, so in practice none). The TIE, Vader's TIE, Slave I, Naboo fighter and shuttle have no
seat. A scene chooses its ships in the scene graph: left-click a ship's row > **PILOT IN COCKPIT** (ticked = on; the
row's name shows "(PILOT)"; a flight group's row: all its members). The scene's `pilots` field holds them
(`cutscene.get_scene` / `cutscene.set_scene`; the file: placed ids, a flight group by its name).

Ctrl+R puts the mode back to `"scenes"`, drops Lua's fits and maps, and turns crew and all pilots off (a mod sets them again when it loads).

---

## Custom levels and the sky

A custom level is a folder `levels\<name>\` with a `level.json` in a mod. Its id is `"<mod>/<name>"`,
such as `"custom_levels/blank"`. For now it runs inside a host level of the game, emptied: by default l15 Endurance (space, its sounds load), with none of the host's own objects or mission scripts (phase 1 of the
custom levels plan). The `custom_levels` mod
puts CUSTOM LEVELS on the main menu and ships the Blank Test Level. Code: `src/runtime/custom_level.cpp`,
`src/runtime/sky.cpp`. Added 2026-11-30, 🟡 not tried in game yet.

`level.json` (every field optional; keys starting with `_` are comments):

```json
{
  "name": "Blank Test Level", "description": "...", "author": "3DTwinkie",
  "host": 15, "empty": true,
  "player": {
    "craft": "xwing",
    "start": { "x": 0, "y": 300, "z": 0, "yaw": 0, "pitch": 0 }
  },
  "sky": "default"
}
```

| Field | What it does |
|---|---|
| `host` | The game level it runs in (0-16, default 15 Endurance). 13 is the old TIE sound test stage, where pausing crashes. A ship-select hangar works too (18 Hoth, 19 Home One, 20 Yavin, 21 Imperial; the mapping is unverified): there the hangar's walking pilot and its row of ships are hidden (not updated, not drawn) and `level.hangar_spots()` says where those ships stood. Use `"empty": false` with a hangar: its room is most likely one of its level objects. Added 2026-12-03 for the Ship Editor (`mods\ship_editor`), untested |
| `empty` | `true` (default): none of the host's level objects (LevelSpawnUpdate) or mission scripts (ScriptRun) run, so only you and the host's world and sky are there. `false`: the host as the game made it |
| `player.craft` | The craft you fly (a `crafts.list()` id, a [craft variant](#craft-variants) too: `"tie_bomber"`). Its sounds load with the level, then it is swapped in. Left out: the last craft flown |
| `player.side` | `"rebel"` (default, left out) or `"imperial"`: the player's side in the level (2026-12-14, the level editor's LEVEL > PLAYER > SIDE). Each new player craft (start, respawn, craft swap) is put on it the way `player.set_team` does. Placed objects keep their own side (their stats panel's SIDE changes one). An imperial player's two wingmen are TIE fighters; the challenge script's sky waves fly X-wings, A-wings, Y-wings and B-wings in place of the TIEs (TIE fighter, interceptor, bomber, advanced) and its walkers are put on the Rebel side |
| `player.start` | Where you start: `x`, `y`, `z` together, `yaw` / `pitch` optional. Left out: where the host puts you. The first run logs that place (tag `level`), ready to copy |
| `sky` | `"default"` (the host's sky), `"none"`, or a name from `sky.list()` |
| `env` | The level's fog, sky tint, light, horizon blend and weather: see [Fog (env)](#fog-env) |
| `mode` | `"edit"` (default): the level loads with **no player craft**; `level.play()` makes it. `"play"`: the craft spawns with the level, as before (the Hangar and the AT-ST test ground use it) |
| `editor` | `false`: never opens in edit mode with the level editor (the Hangar). Default `true` (edit mode levels only, where the level editor is built in) |
| `stage` | `"hangar"`: the level is a hangar (the debug line shows HANGAR) and never listed in Custom Missions unless `"listed": "custom"` says so; left out, a mission. (`"return"` is no longer read, 2026-12-11: a level goes back to where it was opened from, see "Where the player is (nav)"; `level.set_return` still changes it while the level runs) |

What happens: `level.load(id)` starts the host like `level.load`. Once your craft has flown for a
quarter second, the camera is re-attached (a host's opening cutscene could hold it), you are moved to the
start, the sky is set, the craft is swapped in, and `level_start` fires. The level's own script is up
to the mod that has it: `custom_levels` runs `require("levels.<name>.scripts.mission")`, a file that
returns a function, with the level's table.

🟡 Pausing should work in the l15 host (2026-12-01, untested); it crashes with `"host": 13`. There is no music, since the host's scripts start it: use `music.play` in `level_start`.

| Function | Does |
|---|---|
| `level.list()` | Every level pack in the switched-on mods: `{ id, mod, folder, name, description, author, host, craft, crafts, sky, start, mode, editor, type, wingmen, side, listed, core, error }` (`error` when its level.json can't be used; `core` true for a built-in tool's level, leveleditor\, 2026-12-22) |
| `level.load(id [, { editor = true }])` | From the menus: starts the level. A level made in edit mode (`"mode": "edit"`) is played: the craft spawns at its start. `editor = true` opens it in edit mode with the level editor, only where the level editor is built in (elsewhere it is ignored and the level is played). Inside a custom level (added 2026-12-02, untested): leaves it for the main menu and starts that level from there. `true`, or `false` and why |
| `level.current()` | The running custom level's table, or `nil` |
| `level.loading()` | `true` between `level.load` and `level_start` |
| `level.export(id [, { id, name, version, author, description, include_mods }])` | One custom mission as a **missions pack** `.r2mod` to share (2026-12-21, unbuilt): `<user folder>\exports\<id>-<version>.r2mod` with a `mod.json` (`"type": "missions"`, the level's name, author and description unless given; version `1.0.0`; `needs` Rebel Strike when level.json names `"rs:"` models), a `mod.lua` that runs the mission's `scripts\mission.lua`, and `levels\<folder>\` with the mission's files (thumbnail.png also at the top). Placed models it uses from outside its folder (`objects\models` next to the exe, other mods) are copied into its `objects\models`, and the mods it only names (level.json `"mods"`) into its `mods\` (`include_mods = false`: not). Left out, with a note each: files the package whitelist refuses, `_` / `.` folders, models made from other games' files. The package then goes through the installer's own checks. `path, notes` (notes: a list of what was left out), or `nil, why`. The level editor's LEVEL > EXPORT uses it (after saving); `tools\pack_r2mod.py --mission <folder>` does the same from the source tree |
| `level.get_mods([id])` | The mods a custom level uses (the running one without an id): a list of `{ folder, name, version, source, player_version, update }`. `source`: `"map"` it ships them, `"player"` your copy runs, `"off"` yours is switched off, `"missing"` you don't have it. `update`: your copy is newer than the one the map ships. [Maps that ship their own mods](#maps-that-ship-their-own-mods), 2026-12-22, untested |
| `level.get_folder()` | The running custom level's own folder (`""` none). Its `objects\` and `nodes\` files win over every other (map > user copy > engine defaults). 2026-12-16. Was `level.folder()` in the testing build (renamed for the get_x rule) |
| `level.ceiling()` | The flight ceiling height now (any mission), `nil` off a mission. Custom levels raise it to 20000, or to level.json `"ceiling": <height>` when set (2026-12-03, unbuilt). The host's own ceiling stays when it is higher |
| `level.get_view_distance()` | The running custom level's view distance (far clip: terrain and objects past it are not drawn), `nil` when no custom level runs. level.json `"view_distance": <2000-40000>`, default 30000 (originals: Tatooine 8800, Endurance 4000). (2026-12-03, unbuilt) |
| `level.set_view_distance(d)` | Sets it (2000-40000), shown from the next frame; `level.save()` writes it to level.json. Returns `true` or `false, why`. Fog still fades the far ground (the level's fog end), so raise the fog too for a clear view (2026-12-03, unbuilt) |
| `level.play([{ x, y, z, yaw, pitch, real }])` | Edit mode: makes your craft at `player.start` (with a table: there instead, this test only; the level editor's FLY passes the camera, 2026-12-05, unbuilt), and the camera follows it. `real = true` (2026-12-07): REAL PLAY, the level as a player gets it: its PLAY AT LEVEL START cutscenes, then the game's fly-in, then control (see [Cutscenes](#cutscenes)); without it no cutscenes and no fly-in. `world.spawn` objects as they are now become the layout, and the asleep ones wake for the test. `true`, or `false` and why. Acts on the next frame, then `level_play` fires |
| `level.stop()` | Playing: removes your craft (back to edit mode with no craft, as at load) and the camera stays where it was. Every `world.spawn` object goes and the layout from `level.play()` is made again (same place and turn, asleep as before, full health; **new handles**). Then `level_stop` |
| `level.hangar_spots()` | In a custom level hosted by a hangar (18-21): `{ {x, y, z}, ... }`, where the hangar's own (hidden) ships stand, in the order the game updates them (filled in from the level's first frame). `{}` anywhere else. Added 2026-12-03 for the Ship Editor, untested |
| `level.exit()` | Leaves the running custom level the way the pause menu's QUIT does (fade, then where `level.return_to()` says; `level_end` follows). `true`, or `false` and why. Added 2026-12-02 for the Hangar's BACK, untested |
| `level.return_to()` | Where QUIT / `level.exit()` / the award screen's row will go: `"missions"` (the Custom Missions room), `"mission_select"` (the game's mission grid), `"main_menu"`, or the menu page the level was opened from (`"extras"`, a mod's `menu.screen` name, a game screen of `menu.SCREEN`) |
| `level.set_return(where)` | Changes that for the running level (any of those names). `true`, or `false` and why. Added 2026-12-02; menu pages 2026-12-11, untested |
| `level.set_objective(n, words)` / `level.set_objective(n, {text, state})` | The pause screen's objectives in a custom level (2026-12-11): objective `n` (1 - 5) gets its words and/or `state` `"shown"` (the game's pale gold, a dot), `"done"` (green with a tick) or `"hidden"`; one with no words is not shown. All empty at the level's start and when a play test stops. `true`, or `false` and why. (`custom_level.cpp` hle PauseObjectivesLoad: the game's own objective rows, with the level's words, under the game's OBJECTIVES heading.) Added 2026-12-11; tested in game 2026-12-16 |
| `level.get_objective(n)` / `level.clear_objectives()` | Objective `n`'s `{text, state}` (nil past 5); all five emptied. Added 2026-12-11 |
| `level.win([info])` / `level.lose([info])` | Ends the running custom level won / lost: it fades out like QUIT, then the **custom award screen** shows (the result screens' background, the Level Complete or Mission Failed jingle, and one row back to where `level.return_to()` says: BACK TO CUSTOM MISSIONS, BACK TO MISSION SELECT, BACK TO EXTRAS, BACK TO MAIN MENU ...). Not the game's own result screens, so there are no game texts or stats on it: the mod brings its own with `info` (optional): `{ title = "MISSION COMPLETE", lines = { "A LINE", { "ENEMIES DESTROYED", 42 }, { label = "TIME", value = "3:25" } } }`. The title is gold over the rest; a line is a text in the middle, or a label on the left with its value on the right in gold (numbers are fine). Up to 8 lines (a label + value takes two of the screen's 13 free texts: the game's menu screens have 15 text slots, the row and the title take two). Centred texts are centred since 2026-12-16 (they were right-aligned at the middle). ASCII only. `true`, or `false` and why. Test keys in leveleditor\custom_levels: Left Ctrl + Left Shift + W / X. Added 2026-12-02, untested (API\research\award-screen\AWARD-SCREEN.md) **Richer end screen** (2026-12-18, medal system M4, normal rebuild; in api 2026-12-19): `info` may also have `reason` (why it failed: big and red), `medal` (0 none earned, 1-4 or "bronze" / "silver" / "gold" / "ace"; leave it out when the level gives no medals), `new_best = true`, `next` (a dim line at the foot, e.g. "NEXT: ???"), `goals = { {text, state = "done" | "failed" | "missed", bonus = true}, .. }` (up to 12: a tick, a cross or a dash) and `stats = { {label, value, tier = 0-4}, .. }` (up to 8: the value in the colour of the medal it made). With any of these a dark panel (award_screen.h Panel, drawn by gfx/menu.cpp drawAwardPanel) shows them with its own title, the medal picture on the left and its own BACK button (click, or A / Start / B); the game's title, `lines` and back row texts are hidden. The level editor's objectives runner (leveleditor\scripts\objectives.lua) fills them. |
| ~~`level.set_music`~~ | Removed 2026-12-10 : a custom level has no music of its own. Songs come from a cutscene scene's MUSIC and from MUSIC trigger zones (`music.set`); level.json `"music"` is dropped at the next save. |
| `level.ground_maps()` | The game maps a custom level can run on: `{ { host = 0, name = "Tatooine" }, { host = 3, name = "Hoth" }, { host = 6, name = "Kothlis" }, { host = 7, name = "Imperial Academy" } }` (the hosts whose first part has a heightmap; the Maw, Bespin and l12 keep theirs in part 2). Added 2026-12-05 (the editor's TERRAIN panel), unbuilt |
| `level.space_maps()` / `level.space_world()` | WORLD: SPACE (Ison remake, 2026-12-09): the space maps a custom level can run on, `{ { host = 2, name = "Ison Corridor" }, { host = 9, name = "Endor" }, { host = 15, name = "Endurance" } }`; `level.set_terrain{ host = n }` takes them too (no ground there, so `heights` is ignored). `space_world()` is true while a custom level on one is loading or running: no ground, no cloud layer (a level with no env.clouds gets none), no shader planet, the space look (stars, sun, dust) at every height, zones.lua stays in zone 2 and swaps nothing (the map's own sky, fog and light). The editor: TERRAIN > WORLD: GROUND / SPACE. Added 2026-12-09, unbuilt (normal rebuild) |
| `level.get_debris_field()` / `level.set_debris_field(on)` | The game's own space debris field (small spinning debris in a 1200-unit box round the camera, wrapped as you fly; Ison Corridor's, built from its class 140 records: API\research\ison-remake\DEBRIS-FIELD.md). `debris_field()` -> on, available (the field was made at the load: on any map, Ison's pieces and zones are copied into the level's file and its piece models loaded for every custom level, parked while off, so a script can switch it on anywhere); `set_debris_field(on)` -> `true`, or `false` and why: live; `level.save` writes level.json `"debris_field": true` (off by default: the field is parked, not drawn or moved); on, it fills every cell round the camera wherever you fly (its zones made into one that follows you). Shown only over the cloud layer (the space dust's test, weather::spaceNow) unless `level.set_debris_ground(true)` / `level.get_debris_ground()` (level.json `"debris_ground": true`, off by default). The editor: WORLD > SPACE > DEBRIS FIELD, OFF FOR GROUND. Added 2026-12-09; any map + space only 2026-12-10, unbuilt (normal rebuild) |
| `level.get_bounds()` / `level.set_bounds(box)` | The custom level's out-of-bounds box (the game turns the craft back at its sides; only x and z are checked). `bounds()` -> `nil` (the map's own: a ground map's edges, none in space), `false` (none) or `{min = {x, y, z}, max = {x, y, z}}`; `set_bounds(nil | false | {min = {...}, max = {...}})` -> `true`, or `false` and why: live; `level.save` writes level.json `"bounds"` (`false` or `{"min": [x, y, z], "max": [x, y, z]}`; left out = the map's own). Added 2026-12-10 (bare-slate loader), unbuilt (normal rebuild) |
| `level.get_editor_data(key)` | A tool's own per-level value (level.json `editor_data`, key -> string; the challenge maps' options are one, `core.challenge`), or `nil`. Keys 1-64 letters, digits, `_ - .` |
| `level.height_maps()` | The mission maps whose hills can be copied onto a custom level's ground: `{ { level = 0, name = "Tatooine" }, { level = 3, name = "Hoth" }, { level = 4, name = "Prisons of the Maw" }, { level = 6, name = "Kothlis" }, { level = 7, name = "Imperial Academy" }, { level = 12, name = "Asteroid" }, { level = 17, name = "Coastline" } }` (every heightmap on the disc but Bespin's). Added 2026-12-05, unbuilt |
| `level.get_ground()` | The running level's ground now: `{ heights = "own" / "flat" / n, tint = {r, g, b}, map = "own" / n }` (`map` once the textures are in). Added 2026-12-05, unbuilt |
| `level.playing()` | `true` while the level is being played |
| `level.mode()` | `"edit"`, `"play"`, or `nil` outside a custom level |
| `player.exists()` | `true` when you have a craft (`false` in edit mode before the first `level.play`) |
| `player.position()` | Your craft's `{ x, y, z, yaw, pitch }`, `nil` outside a mission |
| `player.set_respawn{ x, y, z [, yaw, pitch] }` | (2026-12-14) Where your craft comes back after it is shot down, as an official mission's checkpoints move it (RestartPosition records). Without `yaw` the heading stays as it was. `true`, or `false` outside a mission. A custom level starts with its player start; the level editor's RESPAWN POINT objects set it when you are shot down (old maps' RESPAWN POINT zones as you fly through) |
| `player.get_respawn()` | That point: `{ x, y, z, yaw, pitch }`, `nil` outside a mission |
| `player.set_ceiling(height or nil)` | (2026-12-17) An extra **flight ceiling** for your craft: it can't climb past `height`, held the way the game holds it under a level's own ceiling (the game's CraftAltitudeLimit 7FC4167C pulls the nose down near it; the snowspeeder's climb fades). Works where the level has no ceiling of its own (no bounds box, a space mission); the level's own still holds when it is lower. `nil` takes it off. Kept until changed (the level editor's FLIGHT CEILING zones set it while the craft is over them). `true`. src\runtime\flight_ceiling.cpp |
| `player.get_ceiling()` | That height, or `nil` |
| `player.set_position(t)` | Moves your craft to `t.x`, `t.y`, `t.z` (missing ones stay) and turns it if `t.yaw` or `t.pitch` is given. `false` with no craft |
| `sky.list()` | `{ name, label, source, used_by, mod, preview }` for `"default"`, `"none"` and every skybox found (`used_by`: the levels that use it; `mod`: a mod brought it; `preview`: it has a picture, `image = "sky:<name>"` in a window): the game's 20 skies (`source` `"the game's (level N)"`; their pictures are `leveleditor\skyboxes\<name>.png`: drawn live from the player's disc by the game's own sky code, moving layers and all, about a second after the pick) and each mod's `assets\skyboxes\<name>\` (px nx py ny pz nz .png, square, up to 1024) |
| `sky.set(name)` | Shows that sky (a name like `"hoth"`; of a path, the last part counts). `false` if no sky of that name is added yet: it switches by itself once it is |
| `sky.reset()` | The level's own sky again (`sky.set("default")`) |
| `sky.get()` / `sky.shown()` | The sky asked for / the one drawn now |

### Sky objects

Our own background objects: planets, moons, suns, a far nebula picture, in **any** level's sky (originals and custom
levels). A sky object is a picture (PNG with alpha) on a quad that always faces the camera, at a direction and a size on
screen, drawn right after the level's sky (the game's own, a swapped skybox, or `"none"`) and behind everything else
(ships and ground in front hide it). The game's own planets work the same way (they are sky layers round the eye:
API\research\sky-objects_working_feature\SKY-OBJECTS.md), which is why they never grow however far you fly. With `parallax` an object can
grow as you fly toward it. Code: `src/runtime/sky_objects.cpp`. Added 2026-12-16 (confirmed in the testing build
2026-12-16 21:26; ported to api 2026-12-16, background-tested), test mod `mods\sky_object_test` (developer, Keypad .).
`sky.get_pictures()` was `sky.list_pictures()` in the testing build (renamed for the get_x rule).

| Function | Does |
|---|---|
| `sky.add_object{ ... }` | Adds one (fields below). Returns its id, or `nil, why` (no picture, a bad field). It lasts for the level it was added in: a new level (or the menus) starts with none, and a mod's go when Lua reloads (Ctrl+R). `save = true` makes it the level's own: `level.save()` writes it to level.json and it stays through Ctrl+R |
| `sky.set_object(id, { ... })` | Changes fields (any left out stay; a new `image` is read). `true`, or `false, why` |
| `sky.remove_object(id)` | Removes it. `true` / `false` (no such id) |
| `sky.clear_objects([all])` | Removes the calling mod's objects (`true`: every one, the level's too). Returns how many |
| `sky.get_objects()` | Every object: `{ id, name, image, yaw, pitch, size, roll, parallax, distance, colour, alpha, additive, hidden, order, level }` (`level`: the level's own) |
| `sky.get_view()` | `yaw, pitch` (degrees) the camera looked at when the sky was last drawn (every frame, with or without objects: BUGS-AND-FIXES 2.117): give them to `add_object` to put a picture in the middle of the screen |
| `sky.get_pictures()` | Every `*_sky.png` there is: in the running custom level's folder, then in every switched-on mod and built-in tool folder (4 folders deep). Each `{ name, file, source, pick, image }`: `name` = the file name without `_sky.png`, `source` = `"level"` or the folder's name, `pick` = give it to `add_object` / `set_object` as `image`, `image` = `"skypic:<pick>"` for a `ui.window` item's picture. Added 2026-12-16 (S4) |

| Field | Default | What it does |
|---|---|---|
| `image` | (needed) | A PNG path inside the running custom level's folder first, then the calling mod's folder (`"assets/moon.png"`; no `..`, no drive), or a `pick` from `sky.get_pictures()`. Any size up to 8192; scaled to a power of two up to 1024 with mip levels. Keep a transparent margin round a round planet |
| `yaw`, `pitch` | 0, 0 | Direction in degrees: yaw 0 = toward -z, 90 = toward +x; pitch up from the horizon (-90..90) |
| `size` | 10 | Degrees across on screen (0.01-170). With parallax: as seen from the map's middle (0, 0, 0) |
| `roll` | 0 | Turns the picture round its middle (degrees). 0 = its top toward the sky's up |
| `parallax` | 0 | 0 = like the game's planets: never changes. Over 0 it sits `distance` from the map's middle in its direction, and that share of the camera's movement counts (1 = a real object that far away): it grows as you close in and slides as you fly sideways |
| `distance` | 100000 | With parallax: how far away it is (100-100000000). Small = it grows fast |
| `colour` | `"ffffff"` | `"rrggbb"` or `{ r, g, b }` (0-255), multiplied with the picture |
| `alpha` | 1 | 0-1, how solid |
| `additive` | false | Added onto the sky (a glow, a sun) instead of blended over it |
| `hidden` | false | Kept but not drawn |
| `order` | 0 | Drawn lowest first: a moon over its planet gets a higher order |
| `name` | `""` | Free text (your own label) |
| `save` | false | (add / set only) The level's own: saved by `level.save()` (where the level editor is built in). A picture from outside the level's folder (a pick from another mod) is copied into the level's `sky\` folder when it saves, so the level carries its own pictures |

level.json, the same fields (pictures inside the level's own folder), made at the level's start:

```json
"sky_objects": [
  { "name": "Loronar", "image": "assets/loronar.png", "yaw": 30, "pitch": 12, "size": 25 },
  { "name": "moon", "image": "assets/moon.png", "yaw": 48, "pitch": 20, "size": 4, "order": 1 }
]
```

```lua
-- a planet in the middle of the screen, growing as you fly toward it
local yaw, pitch = sky.get_view()
local id = sky.add_object{ image = "assets/loronar.png", yaw = yaw, pitch = pitch, size = 30, parallax = 1, distance = 40000 }
```

Only levels that draw a sky show them (every original level and custom level host has one). They are drawn at 0.9 x the
far plane, with the game's fog off (as its sky), unlit (the picture as it is: paint the lit side into it). On ground
levels they sit behind the ground and its mountains the same way. Level editor: WORLD > SKY > OBJECTS
(`leveleditor\level_editor\sky_objects.lua`: ADD PICTURE lists `sky.get_pictures()`, each object's settings; the
editor's own pictures are in `leveleditor\level_editor\sky_pictures\`). Coming later (SKY-OBJECTS.md): lit spheres with
real phases (S2), hiding or moving the game's own sky layers (S3).


A new level always starts with its own sky, so call `sky.set` in the mission (in `level_start` or
`mission_start`). The game's sky draw is OBJsky::Draw (`SkyDraw` 0x7FCEC230); `sky.set("none")`
is the test that it is the whole sky. The level editor's SKY button lists them all with pictures and the levels
that use them, and switches the sky (the F1 / launcher SKYBOXES tab was removed 2026-12-02: skies are a level editor
choice). Skybox drawing ✅ confirmed 2026-12-01.

```lua
events.on("level_start", function(lv)
    print(lv.name, lv.mode)  -- player.position() is nil in edit mode: no craft yet
    sky.set("none")
end)
```

### Fog (env)

Added 2026-12-03 (thread "Plan new sky, weather and lighting system", step 1 of the
environment plan), 🟡 untested. Code: `src/runtime/environment.cpp`.
Custom levels only: original levels keep their own fog. The fog is the host map's fog record (render table 0x7FDBB57C,
read every frame by `FogSetLevel` 0x7FC085EC), so it covers the terrain and every model, and the change shows on the
next frame. The host's own values are put back when the level ends. The view distance (far clip) is not changeable yet.

`level.json`: `"env": { "fog": { "on": true, "type": "exp", "colour": "#8aaaba", "start": 3196, "finish": 27616 } }`
(any field left out: the host map's own). `level.save()` writes it when it differs from the map's own, else removes it.

| Function | What it does |
|---|---|
| `env.active()` | `true` while a custom level's fog is in charge |
| `env.get_fog()` | The fog now (where a fade is going): `{ on, type, colour, start, finish }`; `nil` outside a custom level |
| `env.level_fog()` | The host map's own fog, the same shape |
| `env.set_fog(t, [seconds])` | Changes any of `on`, `type` (`"linear"`, `"exp"`, `"exp2"`), `colour` (`"#8aaaba"` or `{ r, g, b }` 0-255), `start`, `finish` (0-200000, finish more than start), fading over `seconds` (default 0, at once). Setting the look turns the fog on. `true`, or `false` and why |
| `env.reset([seconds])` | Back to the map's own fog |
| `env.match_sky([seconds])` | Fog colour = the sky's horizon colour (`below_horizon` in its `sky.json`; the map's own sky: the map's own fog colour). That match is what makes Tatooine look hazy. `true` and the colour, or `false` and why |
| `env.changed()` | `true` when the fog, the sky tint or the light differs from the map's own |
| `env.get_sky_tint()` | The sky tint now (where a fade is going): `{ amount, colour }`, amount 0-1, colour `"fog"` or `"#rrggbb"`; `nil` outside a custom level |
| `env.set_sky_tint(t, [seconds])` | Mixes the whole sky (the map's own sky and a swapped skybox, clouds included) toward a colour: `amount` 0 (the sky as it is) to 1 (all that colour), `colour` `"fog"` (follows the fog colour as it fades, the default) or `"#0f1216"` / `{ r, g, b }`. Fades over `seconds`. `true`, or `false` and why |

| `env.get_light()` | The light filter now: `{ sun, sun_brightness, ambient, ambient_brightness }` (colours `"#rrggbb"`); `nil` outside a custom level |
| `env.set_light(t, [seconds])` | Recolours the map's light: `sun` and `ambient` colours (`"#a0d070"` or `{ r, g, b }`) multiply the map's own (`"#ffffff"` = as it is), `sun_brightness` / `ambient_brightness` 0-3 (1 = as it is). Fades over `seconds`. `true`, or `false` and why. Shiny models (lit only by their ambient register, such as the Death Star turrets up close) are drawn sun-shaded like their far model: their base brightness follows `sun` (a dark night `ambient` does not turn their shaded sides black), light 0 (the sun) shades them and their shine map is left out |
| `env.reset_light([seconds])` | The map's own light |

| `env.get_horizon()` | The horizon blend now: `{ amount, height, colour }`; `nil` outside a custom level |
| `env.set_horizon(t, [seconds])` | Swapped skyboxes only: a band over the skybox, solid below the horizon and fading out `height` degrees (0.5-60, default 6) above it, at `amount` (0-1, default 1; 0 = off), in `colour` (`"fog"`, the default: the fog colour as it fades, or `"#8aaaba"`). It hides the line where the fogged ground meets a skybox. `true`, or `false` and why |
| `env.get_heat_shimmer()` / `env.set_heat_shimmer(on)` | The heat shimmer the game's Tatooine sky draws round the camera far off (a distort mesh the sky keeps at OBJsky +0xE4; shows only with the map's own sky). Off in custom levels unless turned on; SAVE keeps it (level.json `env.heat_shimmer: true`). The editor's WEATHER panel has the toggle, desert / lava world types turn it on. `true`, or `false` and why. Added 2026-12-05, unbuilt |

| `env.get_weather()` | Rain or snow now: `{ type, amount, wind = {x, z}, colour }` (`colour` `"default"` = the type's own); `nil` outside a custom level |
| `env.set_weather(t, [seconds])` | `type` `"rain"`, `"snow"` or `"none"`, `amount` 0-1, `wind = { x, z }` (world units a second, -5000..5000), `colour` (`"default"` or `"#a0c0ff"`). Left out: as now (rain asked for with no amount: 0.6). The amount fades over `seconds`; to `"none"` over `seconds` the rain or snow fades out, then stops (`get_weather` gives its type with amount 0 until then). Snow at amount 1 is a blizzard: the view closes in to about 1,800 units and goes white (rain at 1: a fifth of the fog distance, grey). `true`, or `false` and why |
| `env.get_fog_banks()` | Fog banks now: `{ amount, bottom, top, colour }` (`"fog"` = the fog colour); `nil` outside a custom level |
| `env.set_fog_banks(t, [seconds])` | Fog you fly through between the world heights `bottom` and `top` (top above bottom): big soft banks far off and small mist puffs that stream past up close, lit by the level's light and by laser fire. `amount` 0-1 (0 = none), drifting with the weather's wind, `colour` `"fog"` or `"#rrggbb"`. `true`, or `false` and why |
| `env.get_clouds()` | The cloud layer now: `{ amount, base, top, scale, colour }` (`"default"` = white-grey); `nil` outside a custom level |
| `env.set_clouds(t, [seconds])` | The cloud layer, always between the world heights 5000 and 6000 (fixed in every level since 2026-12-10, weather.h kLayerBase / kLayerTop; `base` / `top` are ignored): `amount` = cover 0-1 (0 = none), `scale` = shape size (1 = about 3000 units, 0.1-10), `colour` `"default"` or `"#rrggbb"`. Rain and snow fall only below `base`; inside the layer the fog closes in. The amount fades over `seconds`. `true`, or `false` and why |
| `env.get_trails()` / `env.set_trails(t)` / `env.trails_reset()` | The wingtip smoke trails in the cloud layer (drawn like the missile trail OBJFXTrail, CONTRAILS.md): `{ on, test, width, grow, life, alpha, spacing }`. `test = true` trails everywhere; `width` = half-width at the tip (0.3), `grow` = times as wide at the end of its life (4), `life` seconds (1), `alpha` most opaque (0.5), `spacing` units between points (6). Tips = the player craft's model nodes furthest out each side (2 per side when they split in height; log line "wingtip trails: N tips"). Live, not saved. Temporary tuner: wisp_test (TRAIL TUNER). 🟡 untested |
| `env.get_space()` | The space zone's look (over the cloud layer): `{ dust_size, dust_brightness, stars_size, stars_brightness, stars_amount, glow_size, glow_brightness, glare, galaxy }`, each times its default (1 = default), plus `galaxy_tilt` (degrees, default 60), `galaxy_colour`, `sun_size`, `sun2` (a second sun's size, 0 = none), `sun2_angle` (degrees round from the first, default 12) and `sun2_colour` (`"#rrggbb"`); `nil` outside a custom level. 🟡 untested |
| `env.set_space(t)` | Sets any of those (0-4, left out: as now) at once (`galaxy_tilt` 0-180, `galaxy_colour` `"default"` or `"#rrggbb"`): the space dust, the stars (`stars_amount` 1 = 7000), the planet's glow past its edge, the sun's size (`sun_size`) and lens flare (`glare`), a second sun (`sun2`, `sun2_angle` -180-180, `sun2_colour`) and the galaxy band (`galaxy`: its share of the stars and its haze). Brightness 0 = none. Saved as level.json `env.space` when any is not 1. `true`, or `false` and why. 🟡 untested |
| `env.get_flat()` | The flat (no volume) clouds' look (drawn while the clouds are FLAT: graphics.json `volume_clouds` false or the level's CLOUDS TYPE FLAT): `{ deck, deck_opacity, deck_softness, distance, drift, cirrus, cirrus_height, cirrus_size, cirrus_streaks, cirrus_softness, cirrus_opacity, cirrus_colour, white_out, white_out_strength }`; `nil` outside a custom level. Defaults: deck `true`, opacities 1, deck_softness 1 (Rebel Strike's edge), cirrus_softness 1.5, distance 1 (15000 units), drift 1, cirrus 1 (cover times the layer's), cirrus_height 1450, cirrus_size 1, cirrus_streaks 1, cirrus_colour `"default"`, white_out 160, white_out_strength 1. The cover itself is `env.get_clouds().amount`. 🟡 untested |
| `env.set_flat(t)` | Sets any of those at once (left out: as now): `deck` on/off; `deck_opacity` / `cirrus_opacity` / `white_out_strength` 0-1; `deck_softness` / `cirrus_softness` 0.25-4 (more = softer edges); `distance` 0.5-2; `drift` 0-4; `cirrus` 0-2 (0 = none); `cirrus_height` 300-5000 units over the camera; `cirrus_size` 0.25-4; `cirrus_streaks` 0-2 (0 = patchy puffs, 2 = long fibres); `cirrus_colour` `"default"` or `"#rrggbb"`; `white_out` 0-1000 units either side of the deck (0 = none). Saved as level.json `env.flat` when any is not the default. Editor: WORLD > SKY > CLOUDS. `true`, or `false` and why. 🟡 untested |
| `env.get_sun_position()` / `env.set_sun_position{ angle, height }` / `env.set_sun_position(false)` | Moves the level's sun (2026-12-10): `angle` -180-180 degrees round the horizon (0 = +z, 90 = +x), `height` -90-90 over the horizon. Written into the game's sun light record every frame, so the ground, the ships' light, the flares, the shadows and the space sun all follow; `false` = the map's own (put back at once and at the level's end). `env.get_sun_position()` -> `{ moved, angle, height }` (not moved: the map's own sun's). Saved in level.json `env.sun_position {angle, height}`. The sky (the map's own and a swapped skybox) turns round the horizon with SUN DIRECTION so its painted sun stays with the light (not with SUN HEIGHT). Editor: WORLD > LIGHTING and SPACE > SUN IN SPACE: MOVE SUN, SUN DIRECTION, SUN HEIGHT. Added 2026-12-10, unbuilt (normal rebuild) |
| `env.set_space{ nebula = .. }` (the sky nebula) | Ison remake 2026-12-09: a glowing nebula drawn with the stars (gfx/stars_draw.cpp), made to look like Ison Corridor's skybox (green-white wisps curling round a dark eye). `nebula` 0-4 (0 = none, the default; 1 = Ison's brightness), `nebula_size` 10-170 degrees from its middle, `nebula_angle` -180-180 (round the horizon) and `nebula_height` -90-90 (over the horizon) for its middle, `nebula_colour` / `nebula_colour2` (the wisps / the bright cores, `"default"` or `"#rrggbb"`), `nebula_hole` 0-1 (the dark eye, 0.85), `nebula_swirl` 0-4, `nebula_seed` 0-999 (another pattern), `nebula_motion` 0-4 (the wisps slowly drift, turn and change shape: 0 = still, 1 = slow). Drawn over the whole sky (no cut edge). `env.get_space()` returns them; saved in level.json `env.space` while `nebula` > 0. Editor: WORLD > SPACE > NEBULA. Added 2026-12-09, unbuilt (normal rebuild) |
| `env.get_volume()` | The volumetric fog now: `{ on, density, floor, falloff, noise, noise_size, glow, shafts, sky, lights, halo, halo_width, bolt_reach, point_reach, clear, engine_glow, engine_width, clouds, cloud_density, cloud_detail, cloud_motion, wind = {x, z}, running }` (`running`: it is drawing, so the game's own fog is off); `nil` outside a custom level. **PARKED 2026-12-10** (volumetric fog and 3D clouds saved for later; `fogvol::kParked` in gfx/fog_volume.h): still read and saved, nothing draws, `running` stays false. 🟡 untested |
| `env.set_volume(t, [seconds])` | Changes any of them, fading over `seconds`: `density` (times the level fog's own, 0-8), `floor` (world height of full fog) and `falloff` (units above the floor over which it thins to 1/e; 0 = the same at every height), `noise` (0-1, patchy fog) and `noise_size` (50-20000 units), `glow` (0-0.9, brighter toward the sun), `shafts` (0-1, the sun's share of the fog's light: what shadows take away, making light shafts), `sky` (0-1, how much the fog covers the sky), `lights` (0-4, default 3.2, how strongly lasers, explosions and engines light it), `bolt_reach` and `point_reach` (0-400, default 80 and 200: how far round a bolt's path and round an explosion the fog takes their light; close to the camera also at most 0.15 x the distance), `clear` (0-2000, default 100: fog nearer the camera takes no light, as your own guns fire from there), `halo` (0-4, default 0.05) and `halo_width` (0.5-30 units, default 8.5): a bolt's own glow in the fog, drawn along it, stronger in thicker fog; `engine_glow` (0-4, default 0.3) and `engine_width` (1-400, default 100: an engine's halo width as % of its own glow sprite's size, so every ship's halo matches its glow; explosions and sparks: 6% of their light's reach): the same round each engine, explosion and spark; the fog_test mod's FOG TEST window (Left Ctrl+F) sets these live; `clouds` (default `true`: the `env.set_clouds` layer is raymarched as 3D clouds you can fly through, lit and self-shadowed by the sun, also with the level's fog off; `false`: the flat Rebel Strike style deck, see **Cloud layer**), `cloud_density` (0-8, default 1: how thick they are inside) and `cloud_detail` (0-4, default 0.6: how much small noise frays their edges; over 1 the detail also gets finer) and `cloud_motion` (0-8, default 1: how fast their shapes change as they drift, 0 = still shapes; at 1 a whole new set in about 80 s), `wind = { x, z }` (noise drift, units a second), `on`. `true`, or `false` and why. 🟡 untested |
| `env.volume_reset([seconds])` | Back to the defaults (the level's fog as a plain volume). 🟡 untested |

**Volumetric fog** (added 2026-12-04, 🟡 untested; `src/runtime/gfx/fog_volume.cpp`, doc
`research/fog-volume/FOG-VOLUME.md`): in custom levels the
fog is a 3D volume the light passes through instead of the game's distance fog. It starts from the level fog
(`env.fog`, with rain, snow and the cloud layer's changes) and adds height fog, drifting noise, light shafts from the
lighting engine's sun shadows, a glow toward the sun, and laser, explosion and engine light scattered in the fog.
While it draws, the game's own fog is switched off (sky tint and the horizon blend still use the fog colour). Effects,
weather particles and the cockpit, drawn after it, are not fogged. Needs `graphics.json` `"lighting": true`;
`"fog_quality"` `"low"` or `"off"` brings back the game's fog. `level.json`: `"env": { "volume": { "density": 1,
"floor": 0, "falloff": 600, "noise": 0.4, "noise_size": 800, "glow": 0.35, "shafts": 0.6, "sky": 0, "lights": 1,
"wind": { "x": 30, "z": 0 } } }` (written by `level.save()` when not the defaults).

**Weather** (added 2026-12-03, 🟡 untested; `src/runtime/weather.cpp`, new hook `hle SprayParticlesDraw` 0x7FC82774, a
full rebuild): drops and flakes stay put in the world in a box round the camera, so flying faster makes them rush past
faster, and rain streaks stretch with the speed of the air past the camera. They are drawn in each world pass after the
models (depth tested, the game's fog on them), before the effects, the cockpit and the HUD, and never closer than 6 units
to the camera, so none appear inside a cockpit. Drops and flakes are small textured sprites (one 64x64 atlas made by the
bridge: rain streak, flake, fog puff, drop). Around the player's craft they swirl out of a sphere instead of passing
through the hull. The craft's own triangles (captured by the bridge as it is drawn, hook `hle CraftDraw`) catch
the rain where they face the air: a burst of fine spray, plus beads that slide back over the paint with the airflow,
cross onto the next panels and fly off the open edges (the back of a wing); snow sticks a while, creeps back and blows
off. In the cockpit view rain drops run across the glass, faster at speed. Rain, snow and fog banks take the scene's
light (ambient plus sun, through `env.set_light`), so they darken at night and tint in coloured light, and laser bolts
and explosions light nearby drops, flakes and fog banks (the frame's point lights). Heavier rain or snow shortens the view: the fog comes in (up to ~70% closer in a
full blizzard), turns grey (rain) or white (snow), the sky greys over and the sun dims; only what is shown changes, not
the saved fog or light. `level.json`: `"env": { "weather": { "type": "rain", "amount": 0.7,
"wind": [40, 0] }, "fog_banks": { "amount": 0.6, "bottom": 0, "top": 400, "colour": "fog" } }`.

**Cloud layer** (added 2026-12-03): the layer between `base` and `top`; above it, rain and snow stop, so a ground level
can hide a space zone above. `level.json`: `"env": { "clouds": { "amount": 0.7, "base": 2500, "top": 3300,
"scale": 1 } }`. Editor: SKY > WEATHER > CLOUDS %, CLOUD BASE, CLOUD TOP, CLOUD SIZE %, CLOUD COLOUR, CLOUDS ABOVE
CAMERA. The volumetric fog draws it as raymarched 3D clouds (since 2026-12-04). Without them (graphics.json
`volume_clouds` false, launcher DISPLAY > FOG > Volume clouds OFF, `fog_quality` "low" / "off", or
`env.set_volume{ clouds = false }`) it is drawn the Rebel Strike way (2026-12-06, 🟡 untested; decode
`API\research\rebel-strike-sky\RS-HOTH-SKY.md`): one flat cumulus deck at the shader planet's swap line
(`terrain.set_look` `planet_swap`, default half way up the layer), a cirrus ceiling always 1450 over the camera, the
cover setting the gaps (green cutoff, 0.6 = Rebel Strike's 120); within 160 units of the deck a full-screen white-out
(opaque at the deck) hides the ground's one-step swap to the shader planet. The fog doesn't change. In both looks
the game's own fog volume (OBJVolFog, Ison Corridor's nebula haze) fills the layer round the camera while it is
within 3000 of it (weather.h kLayerFog*: 8000 wide, base..top high, opacity 170 at cover 0.6; not a placed object), in
place of Rebel Strike's cloud wisps (removed 2026-12-10, with `env.wisps` / `env.set_wisps`). `colour` tints the deck,
the fog volume and the white-out (default white / (222, 224, 230) / (205, 205, 210)).

```lua
env.set_weather({ type = "rain", amount = 1, wind = { 120, 40 } }, 30)  -- a storm builds over 30 s
env.set_clouds({ amount = 0.9, colour = "#8a8f98" }, 30)  -- storm clouds roll in (the layer stays at 5000 - 6000)
```

**Horizon blend** (added 2026-12-03, 🟡 untested): on by default in custom levels with a swapped skybox (the map's own
sky has its own below-horizon layers). `level.json`: `"env": { "horizon": { "amount": 1, "height": 6, "colour": "fog" } }`,
written when it differs from that default. Drawn by the bridge right after the skybox cube (`gx_bridge.cpp`
`skyHorizonBand`). Use MATCH SKY so the fog colour is the skybox's own horizon colour.

**Light** (added 2026-12-03, 🟡 untested): a swampy green level is `env.set_light{ sun = "#a0d070", ambient = "#70a050" }`.
`level.json`: `"env": { "light": { "sun": "#a0d070", "sun_brightness": 0.7, "ambient": "#70a050", "ambient_brightness": 0.8 } }`.
How: the game's light colours pass through the GX bridge (`gx_bridge.h` `kLightMagic`), which multiplies every light
without distance attenuation (the sun; the terrain's is light 7) and the ambient colour (XF 0x100A/0x100B). Lights that
fade with distance (laser glow, explosions) keep their colour. Unlit things (lasers, engine glows, the HUD) are not changed.

**Sky tint** (added 2026-12-03, 🟡 untested): night fog on a day sky leaves a bright sky band; a tint darkens it to
match. `level.json`: `"env": { "sky_tint": { "amount": 0.85, "colour": "fog" } }`, written by `level.save()` when the
amount is above 0. How: `sky.cpp` brackets the sky's drawing with bridge markers (`gx_bridge.h` `kSkyTintMagic`), and
inside them the bridge draws with GX fog at a constant factor (orthographic linear fog, A = 0, C = -amount).

The level editor's SKY panel has a FOG button with all of this (on/off, type, colour, start, finish, presets, MATCH SKY,
SKY TINT % and TINT COLOUR; NIGHT darkens the sky 85 %, THICK FOG 60 %, SWAMP) and a LIGHT button (SUN COLOUR, SUN %,
AMBIENT COLOUR, AMBIENT %, presets DAY / DUSK / NIGHT / OVERCAST / SWAMP). The FOG presets set the light too. The FOG
panel also has HORIZON BLEND % and BLEND HEIGHT. A WEATHER button: TYPE (none / rain / snow), AMOUNT %, WIND X / Z,
COLOUR, presets DRIZZLE / RAIN STORM / LIGHT SNOW / BLIZZARD / CLEAR, FOG BANKS %, BANKS BOTTOM / TOP, BANKS AT CAMERA.

```lua
events.on("level_start", function()
    env.set_fog({ colour = "#7c7f83", start = 800, finish = 6000 }, 20)  -- a storm rolls in over 20 s
    env.set_sky_tint({ amount = 0.5 }, 20)                                -- and the sky greys with it
end)
```

### Edit and play (no player craft until Play)

Added 2026-12-01 (thread "Decouple the camera from the player craft", phase 2), 🟡 untested. Code:
`src/runtime/play_mode.cpp`. the rule: a custom level has no player craft; the craft is only for playing.

- **Edit mode** (level.json `"mode": "edit"`, the default): the game makes no craft at load (PlayerCreate is
  skipped). The camera shows the level from behind `player.start` (or where the host's camera is); the free cam
  (Ctrl+E) works as anywhere, and when it is turned off the view stays where it was. No HUD. Mods run as in a
  mission (`update`, timers, windows, `world.spawn` puts objects ahead of the camera).
- **Play**: `level.play()` makes the craft at `player.start` and the
  camera follows it. A death respawns you at `player.start` and costs no life; `player_died` and `player_respawn`
  fire as usual, so a level's script can react (`events.on("player_died", fn)`).
- **Stop**: `level.stop()` removes the craft and hands the camera back to the level view (the
  free cam, if on, stays on). Play again makes a fresh craft at `player.start`. (2026-12-02: parking the craft
  in place jittered, so Stop deletes it.)

```lua
events.on("level_play", function(id) print("playing " .. id) end)
events.on("player_died", function(lives)
    if level.playing() then print("down: respawning at the start") end
end)
```

Anything in the game that still reads the missing craft gets zeros instead of a crash (the null page,
`memory.cpp`), and the session log names it once (tag `nullpage`): send those lines so it can get a proper guard.

Edit mode needs the level editor: where it is not built in, `level.load(id, { editor = true })` and `"mode": "edit"`
levels are played (the craft spawns at the start).

**Zones** (every custom level): by the height that counts (the craft's while flying, else the camera's) the sky, fog
and ships' light change through the cloud layer: zone 1 the level's own look, zones 4 / 3 the layer's lower / upper
half (the sky hazes toward the cloud colour, then swaps to the space sky), zone 2 over it the space look (space sky,
no fog, the space light). `leveleditor\_lib\zones.lua` (`require("core.zones")`), run by the built-in `scripts` tool;
its space sky, light and fog come from level.json `editor_data` (`level.get_editor_data`).


## Terrain

Added 2026-12-03 (terrain rebuild step T1, confirmed 2026-12-03; T2 textures installed 2026-12-03, unbuilt). In a custom level whose host has a heightmap (Tatooine,
any ground host), Red Two draws the ground itself instead of the game: the whole map at once, with
its own level of detail, out to the level's view distance. The game still uses its heightmap for collisions and
everything else; only its ground drawing is replaced, so ours is built from the same heights and triangles. Original
missions are never changed. Patch-terrain hosts (the blank test level on Endurance) have no heightmap: nothing changes
there. The ground wears the level's own textures (T2): up to 3 repeating layers per 8 x 8-cell tile, blended by the
tile's mask, as the game blends them (holes where the level's cut-out layer wins). Lit by the level's sun and ambient,
with the level's fog. With textures off (or none found) it is one plain colour.

| Function | What it does |
|---|---|
| `terrain.get_mode()` | `"own"` (our ground, the default), `"game"` (the game's own ground) or `"both"` (ours drawn over the game's: where they don't line up, the game's pokes through) |
| `terrain.set_mode(mode)` | Switches it. `true`, or `false` and why |
| `terrain.info()` | `nil` outside a custom level or without a heightmap, else `{ maps, tiles_x, tiles_z, dense = { x, z, w, h }, origin = { x, y, z }, cell_x, cell_z, height_scale, chunks, own }`: the map in tiles (8 x 8 cells each), its full-detail window in tiles, the cell size, how many 64-cell chunks were drawn last frame, whether ours is on, and `sun = { found, x, y, z }`: the world direction towards the sun ours was lit by (`found = false`: the level's wasn't readable, a stand-in sun high in the south-west was used), and `textures`: what reading the level's ground textures found, one line each (layers, masks, the colour map and its average colour, or why one was skipped) |
| `terrain.heightmap_png()` | The path IMPORT reads (the running custom level's folder + `terrainHeightmap.png`), or `nil` outside a custom level. Added 2026-12-06, unbuilt |
| `terrain.painted()` | `true` when the ground's samples were painted in the paint window (a `level.set_ground` shape drops the paint). SAVE writes them to `heights.s8` in the level's folder and `level.json` `"ground": { "painted": "heights.s8" }`; the level loads them over its shape at the start. Added 2026-12-05, unbuilt |
| `terrain.set_outer{ on, distance, height, rise, size, roughness }` / `terrain.get_outer()` | **Outer mountains** (2026-12-16: the editable area ends in a sharp edge where the paint brush stops): mountains in the out-of-bounds ground past the dense window. A plain at the window edge's height out to `distance` (world units, 0-12000), then a slope over `rise` (100-8000) up to `height` (world units over the plain, 0-400; the 256 height steps cap them, so leave the hills room under the top), ridged peaks `size` wide (200-8000), `roughness` 0 (one smooth wall) .. 1 (separate peaks). Any left out: as now. Written into the LOD ring strips (the game's own heights there: collision, AI; their layout is worked out from the host map and checked, the log line "terrain: outer mountains on" gives the fit per ring; a ring that doesn't fit is left flat) and the tile bounds (our ground). The editable window is never touched; a ground shape or paint keeps them on; a level's start turns them off until its level.json sets them. `get_outer()` -> `{ on, distance, height, rise, size, roughness }`. Editor: TERRAIN > HILLS > OUTER MOUNTAINS. SAVE keeps them (level.json `"ground": { "outer": { "distance", "height", "rise", "size", "roughness" } }`, left out = off; `"on": false` also off). Custom levels with our own ground, not space hosts. `true`, or `false` and why. Confirmed in the testing ground 2026-12-16; ported to api 2026-12-16 (research `API\research\jade-moon_working_feature\outer-mountains`) |
| `terrain.reload_textures()` | Reads the level's **`textures\layer_N.png`** again (N 0-15, any size, scaled to one common size up to 1024) and returns what it found. A PNG replaces that layer of the map's ground (same spot, the map's own scale); a number past the map's layers adds a new layer (scaled like layer 0). `textures\textures.json` `{"layer_12": {"repeat": 512}}` sets a layer's repeat (model units, 16 a cell). The level reads them at its start too (the folder is made then if missing). Added 2026-12-08, unbuilt |
| `terrain.textures_folder()` | That folder (the running custom level's `textures`), `nil` none. Added 2026-12-08, unbuilt |
| `terrain.texture_layers()` | `{ {layer = 0, r, g, b, own}, ... }`: the layers the TEXTURE tool offers (r, g, b: the texture's average colour 0-255; own: a PNG of the level's). Added 2026-12-08, unbuilt |
| `terrain.texture_painted()` | `true` when texture paint is on the ground. Added 2026-12-08, unbuilt |
| `terrain.raise_area(points, size, by, [slope], [bumps])` | Lifts squares of ground (`size` world units a side) round each point of `points` (a flat list `{x1, z1, x2, z2, ...}`) to `by` world units over the height they had before the first raise (never lowers). `slope`: the edge runs down to the old ground over that far past the squares, rounded (0 / left out: a straight wall). `bumps`: lumps up and down that far on the raised top, as Yavin's jungle top (its heightmap: about 10-13 units, 32-64 wide; 0 / left out: flat; added 2026-12-12). Heights, collision and our ground follow next frame (one rebuild a frame); SAVE keeps them as painted heights (heights.s8). Custom levels with our own ground only; returns how many points were queued. Used by the editor's TREES > FOREST (RAISE GROUND: Yavin's jungle is raised ground under the canopy). Added 2026-12-12, unbuilt |
| `terrain.reset_area(points, size)` | Puts those squares back to their height before the first raise (FOREST's ERASE). A paint window stroke makes the current heights the new base. Added 2026-12-12, unbuilt |
| `terrain.paint_area(points, size, layer)` | Paints those squares with a ground texture layer (`terrain.texture_layers()`; -1 = the map's own), one UNDO step; SAVE writes texturepaint.r2t. Added 2026-12-12, unbuilt |
| `terrain.forest_layer()` | Adds Yavin's jungle-top ground texture (read from the disc, l17 layer 0) to this map as its own layer and returns its number (15) for `paint_area`, or -1 if it can't be read. The FOREST brush paints it on the raised top. Added 2026-12-12, unbuilt |
| `terrain.set_forest_tint(t)` / `terrain.forest_tint()` | 0..1: 0 = Yavin's own colours, 1 = shifted to the map's main ground colour. Tints the forest layer, the trees and the canopy pieces together. Custom levels save it (level.json `"ground": { "forest_tint": 0.5 }`). Added 2026-12-12, unbuilt |
| `terrain.dump()` | Writes the ground's textures (`texture_N.png`), colour map, mask atlases (red = intensity, green = alpha) and `terrain.txt` (per layer its texture and matrix, per tile its layers and mask) to `debug\terrain`; returns that folder, or `nil` when there is no textured ground here |
| `terrain.get_look()` | `{ textures, shadows, color = { r, g, b }, ambient, sun, lod, shift_x, shift_z, outer, mountains, curve, orbit, planet_swap, planet_radius, orbit_climb, orbit_look, night, haze, haze_color, detail, clouds, fade, globe_clouds, ocean, ocean_color, sunset, cloud_cover, cloud_speed, relief, glint, tint, water, water_height, water_color, water_clear, water_waves, water_style, water_haze }` |
| `terrain.set_look(t)` | Changes any of those: `textures` (`true`, the default: the level's textures; `false`: the plain colour), `shadows` (`true`, the default: the level's baked sun shadows darken the sun's light; `false`: none), `color` (the plain colour, `{ r, g, b }` 0-255 or `"#rrggbb"`), `ambient` and `sun` (multipliers of the level's ground ambient and of its sunlight; 0-4, default 1 = the game's own), `lod` (world units before a chunk drops to every second sample, doubling each step; default 1500), `shift_x` / `shift_z` (move our ground by cells, for the alignment check; 0 = where the game draws), `outer` (`true`, the default: our ground carries on past the map's edge out to the far clip, from the edge heights up into generated mountains, with no collision there), `mountains` (their height, 0-20000 world units, default 2500), `curve` (seen from the ground: past the play area the ground bends down like a planet's; 0 = flat, else 2000-1000000, default 30000), `detail` (`true`, the default: the level's fine sand ripples near the camera, the game's emboss bump of its detail texture), `clouds` (`true`, the default: the level's cloud shadows sliding over the sunlit ground), `fade` (`true`, the default: as the game, ripples close to the camera and the big soft colour map further out; `false`: the colour map everywhere and no ripples). **The shader planet** (✅ confirmed 2026-12-05, replaces the orbit look): `orbit` (`true`, the default: from the upper part of the cloud layer to `orbit_climb` over its top the real ground fades out over a big per-pixel planet, and half way every object under the layer's base (2500 without a layer) stops drawing; the planet is never shown from closer than a tenth of `orbit_look`; ships keep their size; its colours come from the map's own textures, so a lava map gives a red planet; `false`: the ground stays drawn at any height), `planet_swap` (where in the cloud layer the swap happens, 0 = its base, 1 = its top, default 0.5 = the editor's zone 4 / zone 3 line; 3000 without a layer), `planet_radius` (10000-5000000, default 540000 since 2026-12-08, was 600000), `orbit_climb` (how far over the layer's top the planet looks as far away as it gets, 10-20000, default 1500), `orbit_look` (the height it is then seen from, 1000-2000000, default 91000 since 2026-12-08; on the way up the height climbs from a tenth of it), `night` (how dark the planet's side away from the sun gets, 0-1, default 0.85), `haze` (the atmosphere glow round its edge, brighter on the day side, 0-1, default 0.6), `haze_color` (`{ r, g, b }` 0-255 or `"#rrggbb"`, default `"#9ebfeb"`), `globe_clouds` (`true`, the default: the weather's cloud cover, `env.clouds`, shows as clouds on the planet, drifting with the wind; the 3D cloud layer fades out as they fade in), `ocean` (the share of the planet under sea away from the map, 0-1, default 0.55 since 2026-12-08), `ocean_color` (`{ r, g, b }` or `"#rrggbb"`, default `"#0d2952"`), `sunset` (the orange of the atmosphere edge at the day / night line, 0-1, default 0.7), `cloud_cover` (the planet's own cloud amount 0-1, default 0.45; -1: the weather's, at least 0.65), `cloud_speed` (how fast its clouds drift and change shape, 0-5, default 1.6), `relief` (the sun's shading of its mountain ranges, 0-3, default 1.6, 0 = flat), `glint` (the sun's shine on its sea, 0-3, default 1) (these four added 2026-12-08 for the editor's WORLD > PLANET panel, unbuilt). Custom levels save every planet setting that differs from its default in level.json `"planet"` (`on`, `radius`, `swap`, `climb`, `look`, `night`, `haze`, `haze_color`, `sunset`, `ocean`, `ocean_color`, `clouds`, `cloud_cover`, `cloud_speed`, `relief`, `glint`) on SAVE and set them again at the level's load. `tint` (`{ r, g, b }` multipliers 0-2, default `{1, 1, 1}`: the ground textures and the shader planet's map colours times it; custom levels save it with `level.set_ground`, added 2026-12-05, unbuilt). **Water** (added 2026-12-10, W1 drawing ✅ confirmed 2026-12-10; W2 floor unbuilt): `water` (`true`: a flat water plane is drawn at `water_height` out to the far clip, bent with `curve` like the ground; default `false`), `water_height` (world y, -100000 to 100000, default 0), `water_color` (`{ r, g, b }` 0-255 or `"#rrggbb"`, default `"#143d45"`), `water_clear` (how much of the ground under it shows through, 0-1, default 0.35), `water_waves` (the size of the wave ripples and their shine, 0-3, default 1, 0 = mirror flat). Its sun shine uses `glint`. `water_style` (added 2026-12-16, drawn, saved and reloaded in a background test; the editor button not clicked in game yet): `"water"` (the default) or `"lava"`: the same plane drawn as lava, a dark crust drifting over glowing cracks, lit by its own heat (no sun shading, no sky in it, opaque: `water_clear` and `glint` unused), `water_color` its hot colour (the editor's default `"#ff5a14"`), `water_waves` its flow speed; crafts throw no spray over it and shots splash orange (the `fix_lava_splashes` option); any other value: `false`, nothing changed. This is our own plane in custom levels; the game's own liquid plane on stock maps is `terrain.set_liquid`. `water_haze` (added 2026-12-16; stronger 2026-12-16, BUGS-AND-FIXES 2.112): a heat haze over the plane, 0-1, default 0 (the editor's LAVA turns it to 0.6): the picture (world, effects; not the cockpit or the HUD) shimmers: the surface itself (the lava, and what stands right at its line) from any height, fading over about 45 units above the line, and whatever is seen through a lot of the hot air just over the plane (thickest at the plane, thinning over about 90 units up: low over the lava, the far shore and mountains shimmer too); a screen-space pass from the depth (gfx/warp.cpp) whose ripple pattern is fixed to the world (it rises slowly with time; turning the camera carries it along with the lava, BUGS-AND-FIXES 2.113), nothing runs at 0 or when the player turned it off (graphics.json `heat_haze`, DISPLAY > HEAT HAZE) (cost 2026-12-16, a custom lava level, uncapped, haze switched 1 / 0 every 15 s in one run, 8 x 5 s windows each: 1920x1080 0.862 -> 0.963 ms a frame, +0.10 ms; 2560x1440 2.268 -> 2.587 ms, +0.32 ms (the screen-fixed version before 2.113: +0.13 / +0.20 ms; runs vary by about 0.1 ms); RTX 4070). Any water style; level.json `"water"` `"haze"`. The `lava_pops` mod (Lua only, 2026-12-16, research `API\research\lava-pops_working_feature`) makes bubbles and pops on this lava and on the Maw's (effect files with thrown sprites, OBJECT-JSON.md E2a); a custom level's own on / amount is its level.json `editor_data` `"lava_pops"` (`"on=1;amount=8"`, `level.set_editor_data`; the editor's WATER > BUBBLES / AMOUNT), which wins over the mod's settings there. Custom levels save it in level.json `"water": { "height", "color", "clear", "waves" [, "style": "lava"] [, "haze"] }` (left out when off) and set it again at load. As in the original missions the water is a floor: crafts skim over it (the floor output of GroundHeightAt, which the craft code takes when higher than the ground), walkers keep to the bed under it. Shots, bombs and crashes that reach it hit it as the originals' water (a surface 4 world hit) and splash (W3, ✅ confirmed 2026-12-10). The sky shows in it by fresnel (the horizon's fog colour up to a bluer zenith), and crafts flying low and fast over it (the player's and every world.spawn object, under 60 over the line) throw spray: effect file `objects\effects\water_wake.json` (W4, 2026-12-10, unbuilt). A ground shape copied from a map with water (Kothlis, Coastline...) keeps its sea bed and turns the water on at that map's water line; going back to a shape without water turns it off again unless it was moved. level.json `"water": false` = off over such a sea map (no key = as the shape makes it). The editor's WORLD > WATER panel sets it. Removed 2026-12-05 with the orbit look: `space_scale` (ships stay full size), `globe` (the shader planet always looks like a planet) |
| `terrain.set_look{patches_near = true}` | The map's colour map (its dark patches) stays on near the camera too, the close-up ripple / leaf detail kept (`fade = false` also keeps the patches but drops that detail). Default `false`. Custom levels save it (level.json `"ground": { "patches_near": true }`). `terrain.get_look().patches_near`. Added 2026-12-12 (Yavin's forest ground), unbuilt |


The sample mod `mods\terrain_compare` opens a TERRAIN window (right side, mouse) with Left Ctrl + Left Shift + T (was G,
which flight_test also used; changed 2026-12-05): the mode, textures on or off, light, plain colour and detail, all live and saved as its mod settings (the same values as
F1 > MODS > Terrain Compare > Mod settings). Its status lines show the map, the sun and what the texture read found (`terrain.info().textures`). DUMP TEXTURES calls `terrain.dump()`. It replaces any other
`ui.window` while it shows (one at a time).

## Spawning objects

`src/runtime/world_spawn.cpp` + `src/runtime/level_assets.cpp`; how it works: `API\research\spawning\ANY-LEVEL-ASSETS.md`.
Test mod: `spawn_test` (Left Ctrl+Y, also with the free camera on: a window of every class on the disc). First test
2026-12-01: A-wing, C-3PO, tanker fine; TIE bomber and AT-AT crashed, fixed (untested): the models a class's own code
names are brought along, and a record from another level loses its path (an index into that level's records).

A mod can spawn any object class the game can make, in any level (the blank custom level above all). When the level
has no model for the class, its model and textures are brought over from a level that has them (a small "donor pack"
cut out of that level's data on the disc; it stays until the level ends). The object is made from one of the game's
own level records of that class (the level's own, else one read from another level on the disc), with no mission
script attached.

```lua
world.spawn {
    class = enemy_ships.TIE_FIGHTER,   -- an object class id (objects.*, enemy_ships.*, friendly_ships.*, ...)
    -- where (all optional): x, y, z together, else `distance` (default 300) ahead of your craft
    -- (ahead of the free camera while it is on, Ctrl+E)
    distance = 300,
    yaw = 90, pitch = 0, roll = 0,     -- degrees; no yaw: facing you / the free camera
    from = 3,                          -- optional: take it from this level when it has the class (here l03 Hoth)
    model = "gfxHothTurret",           -- optional: a class with several models (buildings, debris): which one
    frozen = true,                     -- optional: asleep (no AI, no guns, doesn't move; still drawn) until world.set_asleep(h, false)
    act = true,                        -- optional: the game runs it as in a mission (default: held until Lua acts, below)
    custom = true,                     -- optional: its _custom copy, a dumb object only Lua moves (below; few classes have one)
    free = true,                       -- optional: without the level's path and links (a Hoth walker stays off its mission route)
    skin = "NabooStarFighter_wm",      -- optional: wears this model instead of its record's (any model a level on the disc has)
    entity = "skin_turret",            -- optional: a custom entity model (objects\models\<name>.glb + its json's Entity block):
                                       -- its Host class (when class is left out) wearing the .glb (see Custom entity models)
    engine_sound = 0x74,               -- optional: its engine sound (sound id) instead of its class's
    rows = { 2,0,0, 0,2,0, 0,0,2 },    -- optional (2026-12-17): its turn and size exactly, 9 numbers (right, up, nose rows,
                                       -- each as long as its size that way): world.spawned()'s rows; over yaw / pitch / roll
    variant = 2,                       -- optional, Death Star turrets (0x30 / 0x34) only: size 0, 1 or 2 (default: the record's)
    ground = true,                     -- optional: stand it on the ground under its spot (levels with a heightmap: Hoth, ...)
    at_pointer = true,                 -- optional, free camera on: where the mouse pointer meets the ground (else as usual)
    done = function(handle, why)       -- a few frames later (more when the model comes from the disc)
        if handle then print("made", handle) else print("no:", why) end
    end,
}
```

| Function | What it does |
|---|---|
| `world.spawn{...}` | Queues a spawn (above). `free = true` copies the level's own record without its path, links list and record links (as a spawn from another level always is), so the object isn't on its mission route; its scripts are always cut. `keep_id = true` keeps the record's script id (an AT-AT only walks its path with one); use it only in an emptied host, where no mission script runs. `follow_path = "name"` makes it follow that spline path (`path.attach`), `follow_speed` its speed there. Returns `true`, or `false, why` (not in a mission, a class the game can't make, more than 32 waiting). The object comes in `done(handle)`, or `done(nil, why)`. Spawns wait while your craft isn't flying, and give up after 60 s. |
| `world.spawn{class = 0x87, flock = {...}}` | A **flight group**: the game's own invisible formation leader (OBJflock) with its members, made from your numbers: `flock = { craft = 0x23, count = 3, formation = 0, row = 0, spacing = 20, speed = 0 }` (member class; 1-12 members; formation 0 V, 1 trail, 2 V up, 3 rows, 4 box, 5 swarm, 6 finger four, 7 wedge; members per wing / row, 0 = count; spacing in world units; cruise speed, 0 = the record's). No path, no start flag, no engage distance yet. The members are made from a record the game's own missions use as a flock template (an air TIE, X-wing, ...; read from the disc, its model brought over): craft classes 0x23, 0x25, 0x26, 0x27, 0x6C, 0x6D, 0x6E, 0x6F, 0x70, 0x71, 0x75, 0x9D, 0x9F (another one gives `done(nil, why)`). A play test's Stop makes it again the same; `world.despawn` removes its fighters with it. It rides a spline path awake (`path.follow` / the editor's path attach), so its fighters follow. The level editor's FLIGHT GROUP panel uses it, and the free camera draws each one as a blue arrow. Phase 0 test (`mods\flight_test`, Left Ctrl + Left Shift + G). Added 2026-12-03, untested (API\research\flight-paths\FLIGHT-PATHS.md) |
| `world.spawn{class = 0x9E, fog = {...}}` | A **fog cloud**: the game's own fog volume (OBJVolFog, Ison Corridor's green haze and Bespin's cloud banks; API\research\vol-fog\VOL-FOG.md). `from = 2` copies Ison's record (pale green, 3000 x 1500 x 2550, alpha 120), `from = 8` a Bespin one (peach / orange). `fog = { size = {x, y, z}, colour = "#rrggbb", alpha = 0-255 }` sets its own numbers (any left out: the record's; size 0 = the record's). Use `act = true` (its update fades it in). Puff textures: fluffy02 / rim02 when the host level is Ison, else fluffy01 / rim01. Kept through Play / Stop, saved with the level (level.json `objects` `"fog"`), given back by `world.spawned()` as `fog`. Level editor: OBJECTS > FOG CLOUDS (presets ISON NEBULA, WHITE CLOUD, GROUND MIST, BESPIN PEACH / ORANGE, DARK SMOKE; the selected one's WIDTH / HEIGHT / DEPTH / COLOR / OPACITY remake it half a second after the last change; right-click FOG CLOUD; copy / paste keeps its numbers). Spawn confirmed 2026-12-10; fog fields + editor added 2026-12-10 |
| `world.flock(handle [, {quiet = true}])` | A flight group's state: `{ x, y, z, mode, state, count, alive, formation, craft, spacing, speed, row, members = { {object, x, y, z, asleep}, ... } }` (craft / spacing / speed / row: what its `flock` asked for) (mode = its mover: 0 path, 3 ordered, 5 idle; state = 0 flying, 1-4 attacking), or `nil, why`. Also writes it to the spawn log (not with `quiet = true`, 2026-12-09: for a script that asks often). Added 2026-12-03, untested |
| `world.despawn(handle)` | Removes an object `world.spawn` made. `true`, or `false, why`. |
| `world.set_held(handle[, on])` | Holds an object `world.spawn` made (`on`, default `true`) or lets it go (`false`: the game runs it as in a mission: AI, guns, paths). See "Held until Lua acts" below. Next frame. `true`, or `false, why`. Added 2026-12-03, untested. |
| `world.set_asleep(handle[, on])` | Puts an object `world.spawn` made to sleep (`on`, default `true`) or wakes it (`false`): asleep, the game skips its update, so no AI, no guns, no moving (the game's own flag, object +0 & 0x10, read by ObjectListUpdate 7FC0C994; its AI guns hold fire too: AiGunFire hook). Asleep objects are still drawn (since 2026-12-02: the flag is lifted for the draw, hle ObjectListDraw). `true`, or `false, why`. Added 2026-12-01, untested. The free camera's object panel has the same switch ("Frozen") for any object. |
| `world.is_asleep(handle)` / `world.is_hidden(handle)` | `true` / `false` as the object is now, or `nil` (not an object `world.spawn` made, or gone). Asleep: the game's own sleep bit, whoever set it (`world.set_asleep`, a cutscene's FREEZE, the level editor); `world.spawned()`'s `frozen` is only what `world.set_asleep` last asked. Hidden: not drawn (a cutscene's HIDE / FREEZE+HIDE). Added 2026-12-15 |
| `weapon.guns(object)` | The AI guns of an object (its address: `world.spawned`'s `object`, `camera.get_selected()`): `{ {index, fire, from, own, swapped, ammo}, ... }`. `fire`: the function it fires with now; `own`: its own one; `from`: where that kind of gun was seen. Added 2026-12-01, untested. |
| `weapon.get_gun_stats(h [, index])` | An AI object's guns (by handle; a flight group: its first member's; a blockade runner: its own, then its two gun mounts'): a list of `{index, range, cone, burst, shot_gap, burst_gap, random, ammo, aim_assist, lead}`, or that one gun's table with `index` (from 1); `nil, why` without guns. `range`: how far it fires; `cone`: degrees off its aim it still fires at; `burst`: shots in a burst; `shot_gap` / `burst_gap`: seconds between shots / bursts; `random`: extra wait (x gap x 0..1, the game's 0.5); `ammo`: shots left, -1 unlimited (the game's for every gun). `aim_assist`: degrees a shot may bend toward its target (AiGunAimFix? 7FCDF0E8, gun +0xB0); `lead` (turrets only): the bolt speed the turret aims ahead with, 0 = aims where the target is now (the blockade runner's guns: why they miss; SD small gun 900, Hoth turret 400). Values come from the level's record of the object. AiGunInit? 7FCDE874 / AiGunFire? 7FCDEF58. Phase 3, added 2026-12-12, unbuilt. To keep them for a level (EDIT STATS, saved), use the `Gun*` stats keys (`stats.set_object`) instead |
| `weapon.set_gun_stats(h, index or nil, {range, cone, burst, shot_gap, burst_gap, random, ammo, aim_assist, lead})` | Sets any of those on gun `index` or every gun (`nil`); a flight group's handle sets its members'. `ammo` counts down one per shot (the game's own counter) and the gun stops at 0; -1 = unlimited again. Kept until the object dies. Not your craft. `true`, or `false, why`. Example: an SD ion cannon firing every 10 s: `weapon.set_gun_stats(h, nil, {burst = 1, burst_gap = 10})`; a deadly blockade runner: `weapon.set_gun_stats(h, nil, {lead = 600})`. |
| `weapon.set_gun_fire(h, kind [, {index, damage, sound, destroyable, missile_health, hit_radius}])` | An AI gun launches something else instead of its own shot (2026-12-15, research `API\research\turrets\TURRET-GUNS.md`): `kind` = `"homing"` (a TIE fighter's homing missile at the gun's own target), `"proton"` (torpedo), `"cluster"` (cluster missile, seeks), `"bomb"`, `"ion"` (an ion bolt), or `"laser"` (its own shot again). It leaves from the muzzle and with the aim of the shot the gun's own fire function would have fired (that shot, its flash and its sound are caught and dropped; twin guns launch from each muzzle, 2026-12-16), else from a turret's barrel node, the gun's node or the object's middle, bent at the target. The gun keeps its own aim, targets, range, cone, burst and gaps (`weapon.set_gun_stats`: a missile turret may want `{burst = 1, burst_gap = 3}`); the per-object `MissileDamage` / `MissileSpeed` / `MissileTurnRate` stats apply to homing missiles. `h` as `weapon.set_gun_stats` (a `world.spawn` handle, `world.turrets` id, a flight group: all its members); `index`: one gun (default every gun). `damage`: per hit (default the launcher's own: homing 100). `sound`: a game sound id at the muzzle (default per kind: homing / cluster 0xEA, proton 0x5, bomb 0xE9, ion 0x118). `destroyable = true` (2026-12-17): laser bolts can shoot its launches down, `missile_health` (default 1) and `hit_radius` (default 6) as a weapon file's `Destroyable` / `MissileHealth` / `HitRadius` (stats `Weapon`). Until the mission ends. `true`, or `false, why`. |
| `weapon.get_gun_fire(h [, index])` | What gun `index` (default 1) launches: `"laser"` (its own shot), `"homing"`, `"proton"`, `"cluster"`, `"bomb"` or `"ion"`; or `nil, why`. |
| `weapon.types()` | Every kind of AI gun known: `{ {fire, from}, ... }`. Learned from the objects seen in play (`<user>\debug\gun_types.txt`, names can be edited there) plus a few found in the code. |
| `weapon.set_gun(object, index, fire)` | Makes gun `index` (from 1) fire with `fire` (from `weapon.types`), or `nil` for its own again. Lasts until the mission ends. A fire function may read fields only its own kind of object has: untried swaps can crash. `true`, or `false, why`. The free camera's object panel (N) has the same as "Guns". |
| `world.pin(handle[, on[, {y=true, rotation=true}]])` | Holds an object `world.spawn` made on its current spot (`on`, default `true`) while it stays awake: it is still updated and drawn, so walkers keep their walk cycle, but every frame its position (and rotation) is put back and its AI guns hold fire. `y = false` lets the object keep its own height (walkers follow the ground); `rotation = false` lets it turn. `false` unpins. Use it instead of `world.set_asleep` when the object must keep animating. Only AI guns (AiGunFire) hold fire: AI fighters' own lasers still fire while pinned (a held object's don't, see below). The free camera's move / rotate / scale re-pins it where it is put. `true`, or `false, why`. Added 2026-12-01 (Hangar), untested. |
| `world.attach(child, parent [, opts])` | (2026-12-16, attach.cpp; research `API\research\attach\WORLD-ATTACH.md`) `child` rides `parent` from the next frame: put on it after every object list's update (the parent has moved already, so it never trails; its own Update may move it, it is put back), turning and growing with it (world.scale). Either one: a world.spawn handle, a game handle (world.pick / world.info / world.objects) or an address; level objects too. A held (pinned) child's pin moves along. `opts`: `offset = {x, y, z}` its spot in the parent's own axes (right, up, forward; default 0 0 0); `here = true` keeps the spot and turn it has now instead; `node = n` rides one of the parent's model nodes (ModelNodeMatrix 7FC1171C: animated ones too, an AT-AT's head 0x93); `turn = {yaw, pitch, roll}` degrees, relative to the parent / node; `follow_turn = false` keeps its own turn (only the spot follows); `scale = false` doesn't grow with the parent; `rows = { 9 numbers }` with `offset`: a saved pair as `world.attached` gives it (its turn's rows in the parent's axes); `dies_with` what happens to it when the parent dies (its health drops to 0, or it goes): `"destroy"` (default: its own death, `world.destroy`), `"remove"` (gone quietly), `"drop"` (let go where it is). Calling again replaces the child's options. A child moved or turned in the level editor (G / R / S) keeps its new spot on the parent. `true`, or `false, why` (no such object, the same object, a loop: the parent rides the child). Let go at the mission's end. Not yet: its shots still hit the parent. The level editor's HARD POINT saves pairs (scripts\hardpoints.lua) |
| `world.detach(child)` | (2026-12-16) Lets it go where it stands now. `true`, or `false, why` (not attached) |
| `world.attached(child)` | (2026-12-16) `{ parent, offset = {x, y, z}, rows, node, follow_turn, scale, dies_with }` (`rows` once it rides), or `nil` (not attached, or no longer: it or its parent died) |
| `world.children(parent)` | (2026-12-16) `{ child handles }`: those riding it directly |
| `world.pose(handle[, "stand"])` | An AT-AT strikes the pose Hoth's AT-ATs take at the end of their route and stays in it (its head still aims and it still fires). AtatSetPose? 7FD129B0. AT-ATs only. `true`, or `false, why`. Added 2026-12-01, untested. |
| `world.atat_fall(h [, style])` | (2026-12-13) Next frame the AT-AT falls the way the tow cable makes it fall (AtatTowHit? 7FD118DC): it is no longer a target, its level record's script runs (on Hoth that counts toward the mission's AT-AT cutscene, as a tow-cable win does), and it gets `FallenHealth`. `style`: `"up"`, `"collapse"` or `"side"`; left out or `"random"`, the class file's `FallStyle`, else the game's random pick. Any AT-AT: a `world.spawn` handle, a game handle (`world.objects`) or an object. `true`, or `false, why` (not an AT-AT, fallen already, not in a mission). [AT-AT events](#at-ats): `atat_fell`. lua_atat.cpp |
| `world.get_atat_state(h)` | (2026-12-13) `{ state, style, tow, health }`, or `nil` when it is not an AT-AT (or gone). `state`: `"standing"`, `"falling"` (its fall clip plays), `"down"` (lying, can be shot), `"dead"`. `style`: `"up"` / `"collapse"` / `"side"` once it has fallen. `tow`: a tow cable is round its legs. |
| `world.get_route(h)` | (2026-12-15, research `API\research\maw-train\MAW-TRAIN.md`) An object riding one of the level's routes (the game's path records: the Maw train's five cars, AT-ATs, AT-STs, Star Destroyers, flight group leaders, shuttles): `{ route, distance, length, speed, target_speed, waiting, next_event }`, else `nil`. `route` is the path record's number in the level, `distance` how far along it, `length` the whole route, `speed` now and `target_speed` (a speed change still under way), `waiting` `true` while it waits at its start for the mission (the train before it sets off), `next_event` the distance of the next event on it (left out: none). |
| `world.set_route_speed(h, speed [, seconds])` | Its speed along the route, reached over `seconds` (left out or 0: at once), as the mission's own speed changes. 0 stops it. The mission's later speed changes and route events still apply. `true`, or `false, why`. |
| `world.set_route_distance(h, d)` | Moves it to `d` along its route (0 to `length`), keeping its speed and whether it waits. Events it jumps past still run as it rides on (a stop event there stops it). `true`, or `false, why`. |
| `world.atat_explode(h)` | (2026-12-14) Next frame a down AT-AT (its fall finished: state `"down"`, event `atat_down`) dies the game's way: its own Damage gets a head hit worth more than its health, so the game's stats, record bits, the explosion line along its body and its removal all run (`object_destroyed` follows). `true`, or `false` and why: not an AT-AT, dead already, not down yet, already exploding. |
| `weapon.fire(h[, n])` | One call for every kind (API 2.5: was also `weapon.fire_turret` and `control.fire`). A [turret](#turrets) (`world.turrets` id or its `world.spawn` handle): every AI gun fires `n` times (default 1, at most 8 waiting) at its next update, controlled or not. An object `control.take` drives: `n` bolts, one per `fire_interval`, the guns taking turns. Any other object `world.spawn` made: every AI gun fires one shot this frame (`n`: that many, max 16), also while it is pinned or asleep. Where the shot goes is the gun's own aim (its target, if it has one). Fires even while `world.set_weapons_on(h, false)` (Lua's own shots). A gun with ammo 0 (`GunAmmo`) doesn't fire. `true`, or `false, why` (`"it has no AI guns"`). |
| `weapon.launch(handle, kind [, {damage, ahead}])` | One secondary shot from an object `world.spawn` made, next frame, as its own shot (any object, any side): `kind` = `"proton"` / `"torpedo"` (a dumb proton torpedo), `"cluster"` / `"missile"` (a self-seeking cluster missile, as Darth Vader's TIE), `"bomb"` (a Y-wing bomb), `"ion"` (an ion bolt) or `"homing"` (a TIE fighter's homing missile at your craft, through HomingMissileLaunch 7FC71584, so the object's `MissileSpeed` / `MissileDamage` / `MissileTurnRate` count; sound 0xEA; a flight group fires it from its first fighter; API 2.0, 2026-12-11 unbuilt). It leaves from `ahead` units in front of the object's middle along its nose (default 0) and flies the way the nose points. Speed, damage and blast are the player crafts' own (proton: X-wing, cluster: Vader's TIE, bomb and ion: Y-wing) unless `damage` is given. The game's own launchers (`hardpoints.cpp` launchFrom, as the custom weapons use). `true`, or `false, why`. Added 2026-12-11 (thread "Rename the Hangar mod to Ship Gallery", the gallery's FIRE), unbuilt. |
| `weapon.shoot(shooter, {from, to \| dir, look, damage, speed, width, length, sound, ignore})` | One game laser bolt from any point, next frame, as `shooter`'s own shot (its side, its kills, friendly fire as its own guns'). `shooter`: a `world.spawn` handle, an object (`world.turrets` id, `camera.get_selected`) or a handle from `world.objects`. `from` = `{x, y, z}` (or `{1, 2, 3}`), then `to` (a point it flies at) or `dir` (a direction). `look`: `"green"`, `"red"` (default), `"ion"`, `"pink"`, `"pink_large"` or 0-4. `damage`, `speed`, `width`, `length`: the Y-wing's laser numbers when left out. `sound`: a game sound id played at `from`. The bolt passes through its own ship: the shooter, what sits on it (a blockade runner's two guns, a `world.spawn` ship's parts) and `ignore = {handle, ...}` (up to 32, `world.objects` / `world.turrets` ids). `true`, or `false, why`. The Node Guns mod fires ships' Ship Editor LASER nodes with it. Shooter `0` (2026-12-15): **nobody's** bolt (owner -1, no side, as the Death Star trench's hidden gun): it hits whatever it meets, the player included (the level editor's STAY LOW zone). Added 2026-12-11 |
| `world.scale(handle, s)` | Draws a pinned object (`world.pin`), or one a cutscene flies (a puppet: a recorded track or KEYFRAMES; 2026-12-22, untested), `s` times its size, 0.01 - 4 (0.05 before 2026-12-09). Takes any handle; a puppet goes back to its own size when the cutscene lets it go. Looks only: its collision and bound sphere (`world.info` radius) keep their real size, so scale the radius yourself. Survives `world.turn`. Its parts (`world.parts`: a Star Destroyer's guns) follow its size only while it is asleep (`world.set_asleep`): awake, its own update puts them at their full-size spots (2026-12-11). `true`, or `false, why` (`"pin it first (world.pin)"`). Added 2026-12-02 for the Hangar (Home One looked white through the fog from far off), untested. |
| `world.set_power(handle [, on])` | `on = false` powers an object down (2026-12-11, the Ship Editor's hangar: "no engine lights, no sound, etc. not the same as turning off ai"): it still updates, moves and animates, but its sounds play at volume 0 (as asleep / hidden objects') and its engine glows aren't drawn (the AI crafts' flare, FlareAdd, and the glow FX, GlowFxDraw). `on = true` (or left out) powers it up. Any object, as `world.set_position` takes it; forgotten when it is gone or the mission ends. `true`, or `false, why`. Added 2026-12-11, unbuilt |
| `world.get_power(handle)` | `false` while `world.set_power` has it down, else `true`; `nil`: no such object |
| `world.facing(handle)` | `yaw, pitch` of its nose in degrees (yaw 0 = +z, 90 = +x, pitch up +), or `nil`: which way it really points (rebel AI crafts come in at their formation heading, whatever yaw you asked). Added 2026-12-02 for the Hangar, untested. |
| `world.destroy(handle [, mode])` | Blows up an object `world.spawn` made, the game's own way (as the editor's Destroy), next frame. `mode`: `SHIP_DESTROY_INSTANT` (0, explodes on the spot) or `SHIP_DESTROY_CRASH` (1: an AI fighter dives down burning, a TIE falls to the ground (in space: spirals), an AT-ST falls over on its legs); default `world.get_destroy_mode()`, instant unless a script changed it. Capital ships, turrets and the other classes die their own one way whatever the mode. An asleep object wakes first (its death runs in its update). A pinned object stays pinned, so it blows up on its spot, except a fighter told to crash (let go so it can fall). Walkers: the AT-AT's fall is a cutscene's, so it may not fall. `true`, or `false, why`. Modes added 2026-12-02, untested. |
| `world.delete(h)` | (2026-12-17) The level editor's Delete: the object goes from the level outright, no explosion, no wreck, with all its parts (a fighter of a placed flight group: the whole group), and a placed one is no longer saved (`level.save`). `h`: a `world.spawn` handle, a game handle or an address; not your craft. In a mission only. `true`, or `false` and why. The editor's right-click menu has it as DELETE (level edit), as it has DELETE for a placed custom model (`placed.remove_model`), which a right click now picks |
| `world.snapshot(id)` / `world.restore(text)` | (2026-12-19, the level editor's undo) `snapshot`: placed object `id` as a save writes it (JSON text: class, place, turn, size, path, scripts, stats...), or nil. `restore`: makes it again from that text with its own placed id, next frame; refused while that id is in use. In a mission only. `true`, or `false` and why. Untested |
| `world.stash(id)` / `world.unstash(id)` / `world.stashed()` | (2026-12-19, dark UI plan step 6: **sequences**) `stash`: placed object `id` is put away (it belongs to another sequence than the one shown): gone from the world, but `level.save` still writes it in level.json `objects`. `unstash`: makes it again (while editing as it was put away; the editor's undo doesn't note either). `stashed()`: the ids put away. While the level plays (a test, PLAY SCENE, a real play) `stash` only removes it and `unstash` makes it again as placed (from the put-away entry, the test's layout or the level's saved entry) and lets it go as the level's start does; STOP makes the layout again as it was and forgets them; a cutscene's START reset leaves them away. Each `true`, or `false, why`. Used by `core.sequences` (the level editor's SEQ button, the objectives runner). Unbuilt (normal rebuild) |
| `world.get_placed(script)` | (2026-12-23) The level's placed objects that carry object script `script`, as they were placed: a list of `{ id, class, x, y, z, yaw, pitch, rows, script }` (`rows`: its nine row numbers, `script`: its entry). Objects that aren't in the world now are listed too: another sequence's, and editor markers while the level plays. An empty list outside a mission. Confirmed with the respawn points |
| `world.set_destroy_mode([mode])` | The mode `world.destroy` and the level editor's Destroy use when none is given; sets it when `mode` is given. Starts as `SHIP_DESTROY_INSTANT` at each mission. Returns the mode. Constants: `SHIP_DESTROY_INSTANT`, `SHIP_DESTROY_CRASH` (globals, also `world.SHIP_DESTROY_*`). Added 2026-12-02, untested. |
| `world.turn(handle, yaw [, pitch])` | Turns any object by that many degrees: `yaw` round the world's up, then `pitch` tips its nose up. `handle`: a `world.spawn` handle, a game handle (`world.pick`, `world.info`, trigger zones) or the object's address (`camera.get_selected`). A pinned object stays turned. Its draw pose and collision follow (ObjectSpatialUpdate). `true`, or `false, why`. Added 2026-12-02 for the Hangar; any object since 2026-12-07 (cutscenes step 1), untested. |
| `world.set_position(handle, {x, y, z})` | Moves any object (`handle` as `world.turn` takes it; object +0xA8/+0xAC/+0xB0; missing fields stay); a pinned object is pinned at the new spot. Its draw pose and collision follow. An awake object's own update still runs (it may fly off again): make it a `world.set_puppet` to keep it where you put it. `true`, or `false, why`. Added 2026-12-01; any object since 2026-12-07, untested. |
| `world.set_puppet(handle [, on])` | Any object (level objects too; `handle` as `world.turn` takes it) stops running its AI and moves only where Lua puts it (`world.set_position`, `world.turn`), as the original cutscenes' actors: the game's cutscene flag (+0 & 0x20, so its CutsceneUpdate runs instead of its Update) and vtable +0x44 (OnScene?) told it is in a scene. Takes effect next frame. `false` lets it go; every puppet is let go when a cutscene ends and when the mission ends. Not the player's craft. `true`, or `false, why`. Added 2026-12-07, untested. |
| `world.get_puppet(handle)` | `true` while it is a puppet |
| `world.set_landed(handle[, on])` | Turns a placed object's landing pose on (`on`, default `true`) or off: the level editor's LANDED button (Lambda shuttle 0x75 wings folded up, landers 0xA1 / 0xA2 gear down). Saved with the level (level.json `objects` `"landed": true`), kept through Play / Stop; `leveleditor\scripts\default_ai.lua` sets the pose (ai.wings / lander.gear, instant) on every such object and gives it no controller in play, so it stays parked until a script or a cutscene TAKE OFF moves it. `true`, or `false, why`. Added 2026-12-08, untested. |
| `world.set_scripts(handle, list)` | The object scripts a `world.spawn` object carries (2026-12-09, the level editor's ADD SCRIPTS): a list of tables, each `{ name = "land_takeoff", ... }` with that script's settings (strings, numbers, true / false, tables). `nil` or `{}` takes them all off. Only the list: the scripts in `leveleditor\scripts` read it and do the work. Kept through Play / Stop, saved with the level (level.json `objects` `"scripts"`), given back by `world.spawned()` as `scripts`; `world.spawn{ scripts = list }` sets them at once (the clipboard's paste). An object with scripts (or LANDED) is never swapped for a flight group of one in a test, unless each entry has `passive = true` (2026-12-24: a script that leaves its flying to the game). Shared helpers for any mod: `require("core.object_scripts")` (below). `true`, or `false, why`. Added 2026-12-09, unbuilt | Any entry may carry `parts_gone = { part numbers }` (`world.parts` order): those parts are taken off the object quietly as it is made and at once when this changes them; when some come back the object is made again (a new handle, the same placed `id`) and this returns `true, "remade"` (2026-12-10, DAMAGED SHIP).
| `world.parts(handle)` | `{ {index, class, handle, gone, x, y, z}, ... }`, or `nil, why`: the parts a `world.spawn` object's create made as objects of their own (a Star Destroyer: shield bubbles 0x2A, bridge 0x2B, ion cannons 0x2C, small guns 0x2E), in the order made (`index` is the number `parts_gone` names). `x, y, z`: where it sits in the object's own axes (right, up, forward from its origin, real size: `fx.emitter`'s offset), gone ones too. `{}`: it has none. Added 2026-12-10, unbuilt |
| `world.hull_points(handle [, n = 64])` | `{ {x, y, z}, ... }`, or `nil, why`: up to n (max 1024) points on the object's hull, its model's own vertices read from the disc (model_bounds.cpp), spread evenly, in its own axes (as `world.parts`). The same points every time for the same model and n. `nil, "...isn't readable (yet...)"` while the disc index is still being built: ask again. Added 2026-12-10, unbuilt |
| `world.spawned()` | `{ {handle, class, mod, from, frozen, held, object, id, follow_path, follow_speed}, ... }` (`id`: its placed-object id, cutscene puppets, 2026-12-07) (`landed`: its landing pose is on, `world.set_landed`, 2026-12-08) (`scripts`: its object scripts, `world.set_scripts`, 2026-12-09) (`entity`: the custom entity model it wears, `world.spawn{entity}`, 2026-12-17: the level editor's paste keeps it) (`rows`: 9 numbers, its rows now: right, up, nose, each as long as its size that way (S in the level editor; level.json `"rot"`); `world.spawn{rows}` makes one the same, 2026-12-17) (`object`: its address, for `weapon.guns`): the objects `world.spawn` made this mission that are still there (`from`: `"this level"` or `"lNN/PP #n"`). |
| `editor.is_scene_playing()` | `true` while the level editor's PLAY SCENE runs (between `editor.play_scene` and `editor.stop_scene`, or FLY); always `false` where the level editor is not built in |
| `world.spawnable(class)` | `"level"` (this level has it), `"disc"` (it comes from another level), or `nil, why`. |
| `world.spawn_classes()` | `{ {class, model, models = {...}, levels = {n, ...}}, ... }`: every class the game can make that a level on the disc has (empty for the first second or two of the first mission, while the disc index is read). |
| `world.asset_packs()` | `{ {alias, models = {...}, bytes}, ... }`: the donor packs loaded in this level. |


### Held until Lua acts

Plan phase 2, 2026-12-03: "it's blank until the lua script gives
them an action". Added 2026-12-03, **untested**.

Everything `world.spawn` makes is **held** unless the spawn says `act = true`:

- pinned to its spot and turn (as `world.pin`): awake, drawn and animating, but its own AI can't move it;
- its AI guns and its AI lasers are silent (hle AiGunFire, hle AiLaserBoltFire 7FC6F0F0: AI fighters' lasers too), so
  it never shoots on its own. `weapon.fire(h)` still fires it; a turret under `world.turret`
  with `auto_fire = true` fires at will;
- a gun turret has no target and stands level (turn 0, tilt 0) instead of aiming at the player, and a frozen one is
  posed once when it is made (before, it showed its model's rest pose: most point down). `world.turret(t, {...})`
  takes it over as usual;
- `world.set_position`, `world.turn`, `world.scale`, the free camera's move all work on it.

`world.set_held(h, false)` lets it go: the game runs it as in a mission. So does `world.turret(t, false)` for a turret and
`control.take(h)` for a walker. `world.set_held(h)` holds it again. `world.spawned()` says `held`. The play test keeps
whether each placed object was held.

Not covered yet: behavior a class runs in its own update that a pin can't stop (the AT-ST landing shuttle `0xA2` still
plays its landing). Those get a `_custom` copy later (plan phase 5).

**The model guard** (hle ModelCreate 7FC10390): while `world.spawn` makes an object, a model its code asks for by name
that isn't loaded gets a loaded stand-in instead of reading garbage (that crashed the Death Star turrets), and the name
is learned (`<user>\debug\class_models.txt`, class + model). The object is removed and made again once with those
models brought over from the disc; if no level has them, it is kept with the stand-ins.
A part the object makes from another record (a Star Destroyer's guns, bridge and shield bubbles) gets no stand-in: it is
left out of that first try, and made with its own model the second time.

### _custom copies

Plan phase 5. Added 2026-12-03, **untested**. `world.spawn{ ..., custom
= true }` makes a class's `_custom` copy: the game's own object (model, draw, damage) with a function table of ours, a
clone of its vtable where the slots that make it act on its own point at the game's empty functions. Nothing moves or
turns it but Lua (`world.set_position`, `world.turn`, `path.follow`). A class with no copy refuses (`false, why`).
`world.spawned()` says `custom`.

| Class | Copy | What it doesn't do |
|---|---|---|
| `0x8C` asteroid rock (l04, l12: `model = "gfxasteroidsrock03"` .. `"gfxasteroidsrock09"` picks one) | `asteroid_rock_custom` | its update (OBJspaceDebris+::Update 7FD05304): no path (AiMoveStep), no tumbling, no guns |


### Turrets

`src/runtime/turret.cpp`. Thread "Control gun turrets from Lua" (2026-12-02); added 2026-12-02, **untested**. Test mod:
`turret_test` (Left Ctrl+Q, also in the free camera; Left Ctrl+Left Shift+Q drops a turret where the mouse points).

A mod can take over any gun turret, the level's own ones too, and aim and fire it itself. Covered: every class built on
the game's shared turret update (TurretUpdate 7FCF87B8): Hoth turret `0x44` and cannon `0x3F`, the tripods, the Yavin
turret `0x62`, the turbolaser turret `0x38`, the Death Star turrets `0x30` / `0x34`, and the AA / blockade runner
slave guns. Not covered: the Hoth ion cannon, the Maw gun sphere and tower (their own updates).

While a mod controls a turret, the game's own aiming is off for it (it has no target during its update) and its guns
hold fire, so the game never fights the mod. `auto_fire = true` lets the game fire at whatever its guns see, along the
barrel the mod chose. `world.turret(t, false)` gives the turret back: it aims at its own target again (a held one
is let go, see "Held until Lua acts"). A held turret no mod controls stands level with no target.
Turrets `world.spawn` made are turrets from the start, asleep ones too (the level editor places them frozen):
`world.turrets` lists them and `world.turret` / `weapon.fire` on an asleep one runs its update once, so the gun
moves there and the shots go (added 2026-12-03, untested).

A turret `t` is a `world.spawn` handle, or the object itself (`world.turrets()`' `id`, `camera.get_selected()`).
Angles are degrees; the turn and tilt limits are the turret's own (`turn_min` .. `turn_max`, both 0 = all the way
round; tilt `tilt_min` .. `tilt_max`, both 0 = 0 .. 90).

```lua
for _, t in ipairs(world.turrets()) do print(t.id, t.kind, t.turn, t.tilt) end
world.turret(t, { turn = 30, tilt = 10 })          -- hold the gun there
world.turret(t, { aim = { x, y, z } })             -- point at a place (call again to move it)
world.turret(t, { aim = handle_or_object })        -- follow an object (its centre) until it's gone
world.turret(t, { aim = { x, y, z }, speed = 0 })  -- at once (speed: degrees a second; default the game's own)
world.turret(t, { auto_fire = true })              -- the game fires at what its guns see
weapon.fire(t)                                      -- every gun once, at the turret's next update (n: weapon.fire(t, 3))
world.turret(t, false)                             -- back to the game
world.set_team(t, "friendly")                          -- on the player's side ("enemy": the other side)
```

| Function | What it does |
|---|---|
| `world.turrets()` | `{ {id, kind, x, y, z, turn, tilt, controlled}, ... }`: every turret whose update ran in the last second. `kind`: its class name (`"OBJhothTurret"`, `"OBJdeathStarTurret"`, ...). |
| `world.turret(t)` | `{ id, kind, turn, tilt, turn_min, turn_max, tilt_min, tilt_max, turn_speed, target, controlled, auto_fire }` (`target`: the handle the game aims it at), or `nil, why`. |
| `world.turret(t, {...})` | Takes it over (or changes how): `turn` / `tilt` hold the gun; `aim` = `{x, y, z}` or a handle / object points it there; `speed` (deg/s, 0 = at once); `auto_fire`. Returns the same table as above. |
| `world.turret(t, false)` | Gives it back to the game. |
| `world.get_team(t)` | Its side: `"rebel"`, `"imperial"` or `"neutral"`, and the number (1 / 2 / 3); `nil, why` for an object without one. |
| `world.set_team(t, team)` | Changes its side, next frame: `team` = `"friendly"` (the player's side), `"enemy"` (the other one), `"rebel"`, `"imperial"`, `"neutral"` or 1 / 2 / 3. `true`, or `false, why`. Not only turrets: any AI object (ships, walkers, ...) by handle or object. It is the game's own team change (ObjectSetTeam? 7FCDC76C, which a mission script action uses): who it is friends with (friendly fire rules), who shoots at it, and what its guns pick as targets. Neutral guns pick no targets. Since 2026-12-17 its radar blip goes with it (ObjectSetRadarKind? 7FCDC6A0: red for the level's enemy side, green for the other; a player on the other side sees them swapped, as `player.set_team`); a neutral one's blip, and an object without one, stay as they were. The same for EDIT STATS SIDE and a custom entity's `Side`. |

Notes
- A turret that never aimed shows its model's rest pose (most point down). Under control the game sets the model to the
  angles once even if they don't change.
- Which way 0 / 0 points (level or not) is not confirmed yet: tell the thread what the Hangar and `turret_test` show.
- Taking control ends when the turret is destroyed or the mission ends; a Lua reload (Ctrl+R) gives every turret back.
- Log tag `turret` in the session log (`world.get_team`: tag `spawn`).
- `world.get_team` on an AI fighter changes what its guns pick and who shoots at it; whether its flight AI also chases
  the new enemies is untested.

### Player crafts as AI ships

Every player craft has an AI model on the disc (its "wingman model", `<craft>_wm`), the bonus crafts too. An AI ship
takes its model from its record, so `skin` puts a player craft's model on an AI fighter: an AI ship with none of the
player code (no input, camera, HUD). `craft` picks the class, skin and engine sound for you. Only spawns that ask for it
change; original levels are untouched. Added 2026-12-02 (thread "Spawn player craft models as AI ships"), untested.

```lua
world.spawn { craft = "naboo" }                  -- an AI Y-wing wearing the Naboo starfighter, its own engine sound
world.spawn { craft = "slave1", class = 0x23 }   -- Slave I flying as a TIE (Imperial side)
world.spawn { class = 0x6E, skin = "RudolfCar_wm" } -- any class, any model
```

| `craft` | Model (skin) | Flies as (class) | Engine sound |
|---|---|---|---|
| `"naboo"` | `NabooStarFighter_wm` | Y-wing `0x6F` | `0x74` (its own) |
| `"rudi"` | `RudolfCar_wm` | Y-wing `0x6F` | `0x7A` (its own) |
| `"slave1"` | `Slave1_wm` | Y-wing `0x6F` | `0x6A` (its own) |
| `"xwing"`, `"ywing"`, `"awing"`, `"bwing"`, `"snowspeeder"`, `"falcon"`, `"skyhopper"`, `"cloudcar"`, `"shuttle"`, `"tie"` | the class's own | its own AI class | the class's |

- `class` with `craft` keeps the craft's model and sound but flies it as that class (its AI, guns, side).
- The side (Rebel / Imperial) is the class's: a Y-wing host is Rebel, a TIE host Imperial.
- Guns fire from the host class's gun spots, and the engine sound is only changed on hosts whose engine sound is
  known (A-, B-, X-, Y-wing, snowspeeder, Falcon, skyhopper, cloud car, shuttle).
- The models of the Naboo starfighter, Slave I and Rudi's car come from l02/02 (a donor pack, ~350 KB each).
- Spawn test (Left Ctrl+Y) has a PLAYER CRAFTS AS AI group. Research: `API\research\player-craft-models\PLAYER-CRAFT-MODELS.md`.

Notes
- The disc index (which level has which class and model) is read once, in the background, when the first mission
  starts, and kept in `<user folder>\debug\asset_index.txt`.
- Spawned objects follow their class's own AI. Records from another level lose their paths (they point into that
  level's data), so some may stand still. Their sounds may be missing.
- Log lines: tag `spawn` / `assets` in the session log, `world.spawn (...)` in `debug\lua.log`.

---

## Hangar bay

A **hangar bay** is a cleared-out copy of a ship-select hangar as a screen of its own: no custom map, not the level
editor, not the free camera, and none of the game's hangar code or its own hangar model (the room is the disc's model
copied to a .glb, `rl:<model>@full`, drawn as a placed model). The game's hangars before the story missions are
untouched. The Ship Editor runs in the Mon Calamari one; custom missions will pick their craft in one. Added 2026-12-11
(thread "Fix the Ship Editor mod"), unbuilt: new
`hangar_bay.cpp`, normal rebuild with a CMake re-run.

The bays are folders in the built-in `leveleditor\hangarbay\levels\` (`mon_cal`). Each level.json loads like the
ship-select hangar: its host is that hangar level (`"host": 19` for Mon Cal) with `"empty": true`, so the hangar's level
file is emptied (none of its room, pilot, parked ships or decorations) and the copy stands in the hangar's coordinates.
`"stage": "hangar"` (never in a mission list; leaving goes back to the page it was opened from), edit mode (no player
craft), `"editor": false`, the room under `"models"`, and a `"bay"` object: `"spot": [x, y, z]` (where a ship stands:
the middle of the floor), `"floor"` / `"ceiling"` (heights the camera stays between; the room has no collision) and
`"camera": {yaw, pitch, dist, min, max}` (the first view and the zoom limits).

While a bay is open the engine holds the camera and the mouse: any drag spins round the orbit point, the wheel or
Ctrl + drag zooms (both eased), a click counts for `hangarbay.clicks`, and `nodes.pick` casts the pointer's ray.
`camera.marks` are drawn in the bay too. A mod window with `input = "mouse"` keeps the clicks over it. The keyboard
stays the game's (START opens the pause menu).

| Function | What it does |
| --- | --- |
| `hangarbay.open([bay])` | Opens a bay from the menus (`"mon_cal"` the default): `true`, or `false, why`. Its level's `level_start` comes with id `"hangarbay/<bay>"` |
| `hangarbay.close()` | Leaves the open bay, back to the page it was opened from: `true`, or `false, why` |
| `hangarbay.is_open()` | `true` while a bay holds the camera |
| `hangarbay.info()` | `{bay, spot = {x, y, z}, floor, ceiling}` of the bay running, or `nil` (works from its `level_start` on) |
| `hangarbay.camera([t])` | No argument: the orbit `{x, y, z, dist, min, max, yaw, pitch, smooth}`. With a table: changes the fields given (`x, y, z` the point it circles; degrees, yaw 0 looks along +z; `smooth` seconds 0-5; `snap = true` jumps there) |
| `hangarbay.clicks()` | `{left, right, x, y}`: clicks so far (not drags, not on a mod window), where the last one was (fractions of the window) |

```lua
-- open the Mon Cal bay from a menu row, then stand an X-wing in it
local ok, why = hangarbay.open("mon_cal")
events.on("level_start", function(lv)
    if lv.id ~= "hangarbay/mon_cal" then return end
    local spot = hangarbay.info().spot
    world.spawn { class = 0x77, x = spot.x, y = (hangarbay.info().floor or spot.y) + 2, z = spot.z, free = true }
    hangarbay.camera { x = spot.x, y = spot.y + 2, z = spot.z, dist = 18 }
end)
```

## Ship nodes

Named points on a ship's hull for mods to use: where a capital ship's lasers fire from, lights, engines, effects.
They are placed in the **Ship Editor** (EXTRAS > SHIP EDITOR, `mods\ship_editor`): every flying ship stands in the
Mon Calamari [hangar bay](#hangar-bay) (ships bigger than the spot drawn smaller), ADD NODE, then a left click on the hull puts a node
there. Added 2026-12-09 (thread "Build the ship editor with hull nodes"), unbuilt: new `ship_nodes.cpp`, normal
rebuild with a CMake re-run.

**Files.** `<exe>\nodes\class_XX.json` (XX = the class id in hex, lower case: `class_66.json` the blockade runner) is
the base set; the Ship Editor's SAVE writes it. Every enabled mod's own `nodes\class_XX.json` adds nodes, or replaces
the base set's node of the same name. A custom level's own `nodes\class_XX.json` (in its folder; 2026-12-16, map >
user copy > engine defaults) is read last, in that level only: its nodes add or replace by name (`from` = `"map"`),
`"removed": ["name", ...]` leaves nodes out, its `"settings"` change single fields (a file with only `removed` or
`settings` is fine). Read only: the Ship Editor never writes it. A file:

```json
{ "class": "0x66", "ship": "BLOCKADE RUNNER",
  "nodes": [ { "name": "laser_1", "pos": [3.2, 1.5, 20.0], "normal": [0.6, 0.8, 0.0], "tags": ["laser"] } ] }
```

`pos` is in the ship's own axes (right, up, forward from its origin, as `world.to_world` takes them) at its real size,
whatever size the Ship Editor showed it at. `normal` points out of the hull. `part` (2026-12-17, BUGS 2.146): the model
part (model node) it was placed on, `part_pos` / `part_normal` the same spot in that part's own axes: it rides the part
in game whatever pose the model is in (a walker's head as it walks and looks round, a turret's gun as it aims), where
`pos` is only where it was in the pose the editor showed. `nodes.world` / `nodes.to_world` use the part when there is
one; a node without one stays in the ship's own axes. Tags the editor offers: `laser`, `gun`,
`engine`, `light`, `fx`, `mark` (any text works in a file). An `fx` node's **name** says what it is for: names starting
with `damage` (`damage_1`, `damage_2_mirror`; the editor's FX button) are spots for damage
effects. No mod uses them at present (BUGS 2.255). Other mods can use other names the same way.

```lua
-- fire from every "laser" node of a blockade runner
for _, n in ipairs(nodes.find(0x66, "laser")) do
    local x, y, z, nx, ny, nz = nodes.world(ship, n.name)   -- ship: a world.spawn handle
    if x then print(n.name, x, y, z) end           -- (the laser mod fires from here, along nx, ny, nz)
end
```

| Call | What it does |
|---|---|
| `nodes.list(class)` | `{ {name, x, y, z, nx, ny, nz, tags = {...}, from}, ... }`: the class's nodes, the base set first, then the mods' (`from` = `"base"` or the mod's folder name). A node on a model part also has `part`, `px, py, pz` (its spot in the part's own axes) and `pnx, pny, pnz` (its normal there); 2026-12-17. |
| `nodes.find(class, tag)` | The nodes with this tag, as `nodes.list`. |
| `nodes.world(handle, name \| index)` | `x, y, z, nx, ny, nz`: that object's node in the world now (follows it as it moves and turns, and `world.scale`; on its model part as posed now, 2026-12-17), or `nil` when the object or node is gone. |
| `nodes.to_world(handle, node)` | The same for a node table (as `nodes.list` gives it, or one being edited): on its part (`part`, `px` ..) as the model is posed now, else in the object's own axes. `x, y, z, nx, ny, nz`, or `nil` when the object is gone. Added 2026-12-17 (BUGS 2.146) |
| `nodes.save(class, list [, ship name])` | Writes the base set file from a list like `nodes.list`'s (with `part`, `px` .. `pnz` when there): `true, path` or `false, why`. The Ship Editor's SAVE. |
| `nodes.settings(class [, key])` | The ship's own settings for mods: the `"settings"` object of its nodes file (`{key: {...}}`; the base file, then the mods' `nodes\class_XX.json`, field by field), or with `key` just that part (e.g. `"extra_guns"`), or `nil`. Added 2026-12-11 (Extra Guns per ship), unbuilt |
| `nodes.set_settings(class, key, table \| nil)` | Writes that key's settings into the base file `<exe>\nodes\class_XX.json` (`nil` removes it), keeping its nodes; `nodes.save` keeps them too. `true, path` or `false, why`. The Ship Editor's GUNS panel. Added 2026-12-11, unbuilt |
| `nodes.reload()` | The files are read again on next use (after editing one by hand). |
| `nodes.folder()` | The base set's folder (`<exe>\nodes`). |
| `nodes.hull_target(address \| nil)` | The object `nodes.pick` casts against (its address, as `camera.get_selected()` / `stats.object(h).object` give it). While one is set the engine keeps the triangles of its draws (the bridge's hull capture, as the rain on the player's hull uses). |
| `nodes.pick()` | `{x, y, z, nx, ny, nz, distance}` where the mouse pointer's ray (free camera) meets the hull target as last drawn (world; the normal out of the hull), or `nil, why` ("the pointer isn't on the ship", ...). With `part, px, py, pz, pnx, pny, pnz` (2026-12-17) when the triangle hit was drawn with a model part's matrix: that part and the spot / normal in its own axes. |
| `nodes.get_part(x, y, z [, nx, ny, nz])` | `{part, px, py, pz, pnx, pny, pnz}` for a world point on the hull target as last drawn (its normal, default up): the model part drawn nearest it (within 1.5 units) and the point in that part's own axes, or `nil, why`. The Ship Editor files nodes saved before parts were kept, and a MIRROR copy, with it. Added 2026-12-17 |
| `nodes.to_part(handle, part, x, y, z [, nx, ny, nz])` | `{part, px .. pnz}`: a spot (and normal) in the object's own axes (real size) put into that model part's own axes as the model is posed now, or `nil, why`. The Ship Editor keeps a nudged or turned node on its part with it. Added 2026-12-17 |
| `nodes.hull_box()` | `{x1, y1, z1, x2, y2, z2}`: the box round the hull target as last drawn (world space, at its drawn size), or `nil, why`. The Ship Editor stands a ship on the floor with it. Added 2026-12-09, unbuilt |

How the pick works: the ModelDraw hook (terrain.cpp) brackets the target's draws with a marker
(`gfx::kPickHullMagic` 0x5C52E0, 2 values); the GX bridge keeps their opaque triangles in camera space for the frame
(`gfx::pickHull`), and the camera's view at those draws (`[0x7FDE9AD0 + 0x3418] + 0x74`) turns the pointer's ray into
the same space. A draw is the target's when its world matrix stands at the object's origin (within 2) or uses its model
instance (`+0xC8`). Parts that are objects of their own (a Star Destroyer's guns and bridge) aren't part of its hull.

## Engine control

`src/runtime/control.cpp` + `walker.cpp`. (thread "Make walkers
and turrets fully drivable", 2026-12-06). The groundwork the level editor's test drive and cutscene tracks build on:
the engine moves an object itself, one owner at a time, with no AI taking over. Walkers now: AT-ST (class `0x9C`) and
AT-PT (`0x9D`). Turrets come next (`world.turret` until then). Installed 2026-12-06, **untested**.

How a walker is moved: walkers have no steering of their own (their mover only follows a level's path records), so
control steps it inside the game's own walker update (`OBJatst::Update` / `OBJatpt::Update`, hooked), as the path
follower would: speed, heading, a collision ray ahead, then position, matrix, velocity and speed. The head joints are
set before the update poses the model, and the game's update runs with its cutscene flag on for that one call, so the
path step and the head AI are skipped while the game still keeps it on the ground and picks the walk or stand animation
from its speed. Its AI guns hold fire. The head node is read right after, for the camera and `control.head`. Nothing
is written in between frames, so nothing jerks.

| Call | What it does |
|---|---|
| `control.take(h[, options])` | The engine takes it (a `world.spawn` handle, the game's handle or an object address). A held one (`world.set_held`) is let go, an asleep one (editor) wakes. Calling it again on one already taken only changes its options. Always `true`; a problem (not a walker, gone) comes in `done(h, why)` and the session log. |
| `control.release([h][, "hold" \| "ai"])` | Gives it back: held again if it was held before (or `"hold"`), else to the game's AI (or `"ai"`). No handle: every one. |
| `control.input(h, {move, turn, look_yaw, look_pitch, fire})` | Script inputs, -1..1 (`fire` true / false), kept until changed: `move` forward / back, `turn` right / left, `look_*` turn the head at `head_rate`. Refused on a pad-driven one. |
| `control.walk_to(h, {x, y, z} \| nil[, speed])` | Walks there (turns toward it, walks once roughly facing it, stops within a few units; `state().walking_to` turns `false` on arrival). `nil` stops. |
| `control.look_at(h, {x, y, z} \| handle \| nil)` | The head follows a point or an object. `nil`: the head stays. `handle` is a `world.spawn` handle or an object address: a game handle (`player.get_handle()`, `world.info(h).handle`) gives `false, why` and the head stays where it was; give the point instead (2026-12-23). An AT-ST's bolts leave 10 degrees below its head: aim that much higher with `control.set_head` (and `pitch_up = 40`); an AT-PT's go along it. |
| `control.set_head(h, {yaw, pitch, instant})` | The head to these angles (degrees from the body's front; + pitch up), at `head_rate`, or at once with `instant = true` (keyframe playback). |
| `weapon.fire(h[, n])` | `n` bolts (default 1), one per `fire_interval`; the guns take turns (API 2.5: was `control.fire`). |
| `control.state(h)` | `{handle, object, kind, input, x, y, z, heading, speed, max_speed, head_yaw, head_pitch, blocked, walking_to, health}`, or `nil`. `kind` is `"AT-ST"` or `"AT-PT"`; `blocked` = the collision ray stopped it. |
| `control.head(h)` | The head pose for cutscene keyframes: `{yaw, pitch, heading, x, y, z, right, up, forward}` (yaw / pitch body-relative degrees, `heading` the body's world yaw, position and axes of the head node in the world; the last six once it has been drawn). |
| `control.controlled()` | The handles under control. |
| `control.camera(h \| nil[, view][, {yaw, pitch, distance, fov}])` | Puts the game camera on it (rig holder `"control"`): `"chase"` orbits the walker's centre along where the head looks (looking up swings it down behind; never under its feet), `"mount"` in the head, `"orbit"` round it (`yaw`, `pitch`, `distance`). `nil` or `"none"` gives the camera back. |

Options for `control.take` (all optional): `input` (`"script"`, default, or `"pad"`: port 1 drives it, see below),
`camera` (`"chase"` / `"mount"` / `"orbit"`: as `control.camera` once taken), `speed` (AT-ST 22, AT-PT 16 units/s),
`back_speed` (0.5 x speed), `accel` (30), `turn_rate` (50 deg/s), `head_rate` (110 deg/s), `look_smoothing` (0.08 s, 0 = snaps), `mouse_sensitivity` (1 = the F1 mouse setting), `head_yaw_max` (100), `turn_all` (2026-12-17: `true` the head turns all
the way round, no `head_yaw_max`, the short way to its target; default: its Entity's `TurnAll`, else false),
`pitch_up` (30), `pitch_down` (25), `fire_interval` (0.3 s), `collide` (true: a ray ahead stops it at walls and
buildings), `eye` (camera height above the head node, 12), `back` (chase distance, 45), `camera_smoothing` (0.6 s: the
chase camera's height eases so the walk's bob doesn't shake it), `flip_head_yaw` / `flip_head_pitch` / `flip_turn`,
`done = function(h, why)` (it ended: `"released"`, `"destroyed"`, `"the mission ended"`, or why it couldn't start).

`input = "pad"`: main stick (WASD) walks and turns, C-stick (IJKL) turns the head, A (or the right trigger) fires, Z
centres the head. The mouse looks: moving it turns the head left / right and up / down (the pointer is captured;
F1 > Controls mouse sensitivity and invert Y apply, times the `mouse_sensitivity` option), the left button fires, the
middle button centres the head. Mouse look and the keyboard pause while a menu, the pause screen or a mod window is
open; in the editor the free camera hands the keyboard to the game while you drive (and takes it back after). The
head eases after the mouse or a target (`look_smoothing`, 0.08 s) and the sticks' head turn eases in and out, so it
moves smoothly. Let go, a walker finishes its step at a slow pace, and the AT-ST's walk and standing pose crossfade (the game's own animator mixes them; it used to snap) (`engine_scripts\walker_control.json`: settle_speed, settle_max, stance_phase, blend_to_stand, blend_to_walk). Shift (or B on a controller) held walks 1.5 x faster. Those controls don't reach the game while it drives; START and the d-pad stay the game's. One
pad-driven object at a time. The player's craft is not
parked any more (the old `walker.drive` did): in the editor there is none, in a mission it keeps flying.

```lua
world.spawn { class = 0x9C, free = true, done = function(h)
    if not h then return end
    control.take(h, { camera = "chase" })
    control.walk_to(h, { x = 0, y = 0, z = 500 })
    control.look_at(h, player.position())
end }
```

Log lines: tag `control` in the session log (taking, ending, what the collision ray hit), `control:` in `debug\lua.log`.

### Pickups

The spinning cone from the missions (the ship-swap points, and the fly-through course on Tatooine) as a plain object:
class `0x0A`, "PICKUP RED / GREEN / BLUE" in the level editor's OBJECTS list (group PICKUPS AND TRIGGERS). `world.spawn` makes it with
no parked craft and no mission script, so it spins, fades in and blinks but does nothing by itself. When the player
flies through it, the event `"pickup"` goes to every mod, and your script decides what happens.

```lua
world.spawn { class = 0x0A, x = 0, y = 120, z = 400, done = function(h)
    if h then world.pickup(h, { rearm = false }) end  -- one use only
end }

events.on("pickup", function(handle, object)
    sfx.play(0x1E1)
    log("flew through pickup " .. handle)
end)
```

| Call | What it does |
|---|---|
| `events.on("pickup", function(handle, object))` | The player flew through one of the pickups `world.spawn` made. `handle` is its `world.spawn` handle, `object` its address. For a cone linked to a parked craft it fires as the landing starts. |
| `world.pickups()` | The pickups made with `world.spawn` that are in the level now: a list of `{handle, object, on, color, rearm, show_range, craft}`. |
| `world.pickup(h)` | One pickup's state, as in `world.pickups()`. `h` is a `world.spawn` handle or an object address (the game's own cones work too). `nil, why` when it is not a pickup. |
| `world.pickup(h, {on =, color =, rearm =, show_range =})` | Changes it and returns its state. `on = false` turns it off (hidden, no event). `on = true` turns it on again. `color` is one of the game's three: `"red"` (default), `"green"` (Tatooine's next waypoint) or `"blue"` (a craft swap point), or one of its own: `"purple"` or any `"#rrggbb"` (2026-12-23, 2.249; the cone pulses from a dark to the full colour); only the look changes. The state gives the colour back the same way. `rearm = false` turns it off after one fly-through (default `true`: it arms again once the player is 100 units away). `show_range` is how near the player has to be for it to fade in (default 1000). `craft` (2026-12-22) links it to a parked craft: the `world.spawn` handle of one of classes 0x0B-0x17 (PARKED X-WING ...), `0` to unlink. A linked cone is the game's own ship-swap point: flying through it (from above its middle), the player goes into the landing pose at the cone, the camera turns onto the parked craft, the player is switched into it where it stands (the wingmen too), and the craft they left is parked there instead, with its health. With `rearm` (default) the cone arms again 50 units away and a second fly-through swaps back; `rearm = false` turns it off after the swap. The parked model of the player's craft is brought over from the disc while it is linked (a level without it stopped the game); until it is in, a fly-through is a plain one. |

**Ship-swap points in the level editor (2026-12-22):** right-click a placed PICKUP > SCRIPTS > CRAFT SWAP, no script
needed. PICK SHIP (then click a placed ship, or Shift-click it from the cone) says which ship it swaps to. A PARKED ship
makes it the original missions' swap point (Hoth's X-wings at Echo Base): the game's landing pose, the swap into that
ship, the ship left parked there. Any other ship the player can fly (an AI fighter, a flight group, a custom-model ship:
its class says the craft, `leveleditor\_lib\ship_craft.lua`) or none (SWAP TO): the player lands at the cone
(`player.land`), changes to that craft there (`player.swap_craft`: WINGMEN, FULL HEALTH) and takes off
(`player.take_off`); the ship itself stays as it is. ONE USE off lets the player swap back (the next pass in that craft
gives back the one flown before). Entry `{ ship = placed id, craft, wingmen = "match" | "keep", full, once }` (maps
saved before: `parked`). In play the cone shows blue. A cone that comes later (Hoth's switches on with the cutscene after the
AT-ATs) also gets HIDDEN FOR CUTSCENE and is called from a cutscene or the mission graph. Runs in
`leveleditor\scripts\craft_swap.lua`.

How the game tests a fly-through (`OBJcraftSelect::Update`): only the player, while flying, within 50 units of the
cone's middle and past the plane through it. The 50 units are the same for every cone. In a custom level's edit mode
there is no craft and the game does not update the cone, so it is kept shown and spinning for the editor. It reacts
once the level plays.

## AI brains

`src/runtime/ai_brain.cpp`. (thread "Let Lua scripts control the AI").
**Phase 0 added 2026-12-06, ✅ steering confirmed by 12:13 UTC** (a TIE taken, flown straight, circled). Phase 1
(`weapon.auto`, `ground` / `nose` in `ai.state`, flight groups) added 2026-12-06, unbuilt. Test mod `ai_test` (Left Ctrl +
Left Shift + A: TIE or FLIGHT GROUP, CIRCLE, STRAIGHT, STRAFE = strafing runs at an invisible ground target).

Lua takes over where an AI craft flies, while the game's own steering still flies it: it banks and turns like the
game's AI, it just goes where your script says. A script sets a goal a few times a second (10 Hz is plenty); the
engine steers to it every frame. **Custom missions only** (2026-12-06): `ai.control` refuses in the original
missions. An original map imported as a custom level is a custom mission.

```lua
local tie = world.flock(group).members[1].object  -- a flight group member (its object address), or a handle
ai.control(tie)                                     -- Lua-driven from the next frame; straight and level until a goal
events.on("update", function(dt)
    local s = ai.state(tie)
    if s and s.driven then ai.steer_to(tie, 0, 800, 0, 180) end  -- fly at this point, at speed 180
end)
ai.release(tie)                                     -- the game's AI again
```

| Function | What it does |
|---|---|
| `ai.control(h [, {speed}])` | Makes the craft Lua-driven. `h`: a handle, or an object's address (`world.flock(h).members[i].object`). A flight group's handle (class 0x87) takes the group's invisible leader: it has no mover, so the engine flies it itself (nose turns at most 0.8 rad/s toward the goal, 120 a second unless `speed`) and its fighters follow it (and still break off to fight on their own). No goal: it flies straight and level at the height it has when `ai.control` is called. Called again it drops its goal. `speed` = target speed (0 / none: the speed it had when taken). `true`, or `false, why` (`"custom missions only"`, `"no such object"`). |
| `ai.release([h])` | The game's AI flies it again (a flight group member goes back to its slot). No `h`: every craft this mod drives. |
| `ai.steer_to(h, x, y, z [, speed])` | Fly at this point until the next call. `true`, or `false, why`. |
| `weapon.auto(h, on [, rate])` | Its AI guns fire `rate` shots a second (default 5, 0.5-30) while `on`, along their barrels: where Lua points it (the guns' own target is ignored for these shots). A flight group: every member's guns. Stops by itself if it has no AI guns (logged). `h` needn't be under `ai.control` (2026-12-24, built, not run): then only its guns are Lua's and the game, or its path, flies it on; custom missions only. `true`, or `false, why`. |
| `ai.evade(h, style [, opts])` | Dodging on top of wherever it is steered. `style`: `"jink"` (sudden swerves to alternate sides, a bit up or down, each held 0.35-0.9 s), `"roll"` (barrel rolls: one corkscrew turn round its line in 1.1 s, rolling round its nose), `"both"` (mostly jinks, about one in four a roll), `false` (off). `opts`: `when` `"always"` (default) or `"aimed"` (only while the player's craft points at it, and 1.5 s after), `size` (how far off its line, at 600 ahead; default 200), `pace` (x faster swerves; default 1), `range` (default 1200) and `cone` (degrees, default 18) for "aimed". Flight groups only jink. `true`, or `false, why`. |
| `ai.speed(h, s)` | Target speed (0 = the speed it had when taken). It eases to it with the craft's own acceleration. |
| `ai.state(h)` | `{ handle, x, y, z, speed, nose_x, nose_y, nose_z, driven, steering, why, goal_x, goal_y, goal_z, ahead, firing, game_fire, ground, evade, evading, rolling, threat, threat_dist, threat_aim, mod }` or `nil` (gone). `evade`: its `ai.evade` style; `evading`: dodging now; `rolling`: in a barrel roll; `threat`: the player's craft points at it within the evade range/cone; `threat_dist` / `threat_aim`: how far the player's craft is and how many degrees off its nose this one is (only while the player flies). `nose_*`: where it points (unit vector); `ground`: the ground's height under it, every 0.1 s while Lua drives it (none over no heightmap). `steering`: the engine steered it in the last half second; `why`: why it can't be (below); `ahead`: how far ahead of its nose the goal is (the game's own measure: negative = behind it). |
| `ai.controlled()` | `{ handle, ... }` of every Lua-driven craft. |
| `ai.attack(h, targets [, add])` | **The game's own attack order** (2026-12-09, thread "RS TIE spawns"; unbuilt), the one mission scripts give with action A41 (`add = true`: A43, kept with its old targets): `h`'s vt+0x54 (`AiSetTarget?` 7FCDCFB4 for every AI class: fighters, flight groups, capital ships, turrets, walkers; `OBJflock::SetOrders?` 7FCF49C0 for a flight group, which then chases the target and gives it to its fighters). `targets`: `"player"`, a handle (or object address), or a list of up to 20 of them: the first replaces its targets (unless `add`), the rest are added; ones that are gone are skipped. The game's AI flies and fights; Lua doesn't drive it (not `ai.control`). Any mission (only when a mod asks). Given next frame: `true`, or `false, why` (no such object, a target that isn't `"player"` or a handle); the log says when the object or every target is gone. API\research\ai\AI-SCRIPTING.md section 3 |
| `ai.clear_attack(h)` | (2026-12-24, not run) A flight group's attack order ends, as script action A41 without a target ends it (`OBJflock::ClearOrders?` 7FCF4E34), and its mover idles again (mode 5): its fighters follow its path (`path.follow`) or patrol point again, which they don't while an attack order lasts. Given next frame, after orders given before it. `true`, or `false, why` |
| `ai.set_patrol_point(h, {x, y, z})` | (2026-12-24, not run) Where the fighters of a flight group without an attack order fly (flock +0x17C). The game draws a new point near the group about 5 s after the last call, so call it as the point moves; `world.set_position` alone moves only the invisible leader. `true`, or `false, why` |
| `ai.target{x, y, z [, side] [, class] [, name] [, yaw] [, ground]}` | An **invisible target** (2026-12-06): an object the game's AI treats as one of `side` (`"rebel"`, the default: the Empire's craft go for it; `"imperial"`: the Rebels' do), never drawn, never moving, **not destroyable** (its death would run in its update, which never runs). Lua brains steer and shoot at its spot (`ai.steer_to` + `weapon.auto`), for missions and cutscenes. Made of `class` (default 0x4B, a Rebel tripod gun: whether every AI picks it as a target is being tested) a few frames later, held asleep by the game's flag 0x10 that ai_brain.cpp sets every frame. Returns its `id`, or `nil, why`. It stays until `ai.remove_target(id)` or the mission's end (Ctrl+R keeps it). `name`: unique (a second target of that name is refused), for `ai.find_target` and a trigger zone's `target`. `yaw`: its facing in degrees (where a landing craft will point; default 0). `ground = true`: stood on the ground below `x, z` (heightmap levels), and its `y` follows the object's. Name, yaw and ground added 2026-12-06 (shuttle plan phase 2), confirmed in game. |
| `ai.remove_target(id or name)` | Removes it. `true`, or `false, why`. |
| `ai.find_target(name or id)` | Its `ai.targets()` entry, or `nil`. Added 2026-12-06. |
| `ai.move_target(name or id, {x, z [, y] [, yaw]})` | Moves / turns it (made again there: same name, side, class, ground; a new id). `true`, or `false, why`. Added 2026-12-06, unbuilt. |
| `ai.revive_targets()` | Targets with no object (`lost`: made in the editor's edit mode, which makes none, or a play test's STOP took it) get one. leveleditor\scripts calls it once a second in play tests. Added 2026-12-06, unbuilt. |
| `ai.targets()` | `{ { id, name, x, y, z, yaw, ground, side, class, handle, ready, lost, mod }, ... }` (`handle` once made, `name` when it has one, `lost`: no object now, see `ai.revive_targets`). In the level editor every target is drawn as a white arrow on the ground pointing its yaw, its name over it (trigger_zones.cpp, while the zones are shown; 2026-12-06, unbuilt). Made in edit mode, a target gets no object until a play test. |

What phase 0 does and doesn't do:

- Any flying AI craft with a mover can be taken: flight group members (`world.spawn{class = 0x87, flock = ...}` or
  a mission's), crafts on a record path, crafts with an order. It stays in its flight group (the group just doesn't
  steer it) and goes back to its slot on `ai.release`.
- Not taken (`ai.state(h).why`): ground movers (walkers, tanks). A craft with no flying AI (a lone fighter placed on
  its own, a `_custom` lander: no mover) is flown by the engine itself, as a flight group's leader (2026-12-06).
- Its guns are also still the game's: it shoots at what its AI targets on its own, besides `weapon.auto`, unless
  `world.set_weapons_on(h, false)`. Evade (`ai.evade`) added 2026-12-06, unbuilt. The built-in brains (attack, defend,
  patrol, flee, evade, hold, escort) are the next phase.
- A flight group member stays Lua's: `OBJflock::Update` turns and moves members itself, so its matrix, velocity and
  speed are put back after it (`hle OBJflockUpdate`).
- A held or pinned object (`world.spawn` without `act = true`) is put back on its spot every frame: let it go first
  (`world.set_held(h, false)`).
- Everything is let go at the mission's end and on Ctrl+R.

How (for engine work): every AI object's update steps its mover through `AiMoveStep?` 7FCE54F8 (r3 = its move
control obj+0x10C; +8 a state block: +4 the mover, +0xC the mode: 0 record path, 1 flight group slot, 2 the mover's
order, 4 ?). `hle_AiMoveStep` runs the game's step for everything else; for a Lua-driven craft it calls
`AiSteerToPoint?` 7FCE0F50 with the goal (FollowPlayer's turn arguments, as `wingmen.defend`), `MtxOrthonormalize?`,
`AiSetSpeed?` 7FCE1A80 (speed + velocity) and the object's vt+0x1C, as a flight group member's own step does.

### AI brains (built in)

Added 2026-12-06 (chosen: "built-in brains"), untested. A brain thinks ten times a second for a craft and steers it
with the `ai.*` calls above. The built-in ones are Lua in `leveleditor\ai_brains\brains\` next to red_two.exe (a
built-in tool, loaded before the mods): edit the defaults at the top of a brain's file and press Ctrl+R. Custom
missions only.

| Function | What it does |
|---|---|
| `ai.use(h, name [, opts])` | `h` (a handle or an object address) gets that brain: Lua drives it (`ai.control`, `opts.speed`) and the brain thinks. Another `ai.use` swaps brains. `"game"` (or `false`): the brain stops and the game's own AI has it again (`ai.release`). `true`, or `false, why`. |
| `ai.define(name, brain)` | A brain of a mod's own: `{ think = function(ctx), start = function(ctx), stop = function(ctx), defaults = { ... } }` (`start`, `stop`, `defaults` optional). A brain that errors stops and its craft goes back to the game. |
| `ai.brain(h)` | Its brain's name and opts, or `nil`. |
| `ai.brains()` | The brains' names. |

| Brain | What it does | opts (defaults) |
|---|---|---|
| `hold` | Circles its spot (the editor's default AI) | `at` (where it is), `radius` 200 |
| `patrol` | Flies round a route, again and again | `points` `{ {x, y, z}, ... }` or `path` (a spline path's name), `loop` true (false: there and back), `reach` 150. No route: a square 1600 wide round it |
| `attack` | Strafing runs: flies at the target shooting, breaks off close (or low), extends and climbs, turns back. With no target it takes the nearest enemy; none anywhere: circles | `target` (`"player"`, a handle, `{x, y, z}`, `{ target = ai.target id }`), `range` 3000, `fire_range` 800, `aim` 12 (degrees), `rate` 6, `break_off` 150, `extend` 2.5 (s), `climb` 250, `game_fire` true, `evade` (style while aimed at) |
| `defend` | Circles what it guards; chases enemies that come near it, back when they are gone or past the leash | `anchor` (`"player"`, a handle, a point; default where it is), `radius` 300, `height` 80, `engage` 1000, `leash` 1800, attack's run options |
| `flee` | Runs from a threat at speed, jinking while aimed at; cruises once far enough | `from` (default the nearest enemy), `speed` 220, `safe` 3000, `evade` "jink", `height` 150 |
| `evade` | The target in a chase (the example): flies its route (as patrol) or straight, dodging | patrol's route options, `style` "both", `when` "aimed", `size`, `pace` |
| `escort` | Flies beside a leader at its pace; goes after enemies near the leader | `leader` "player" (or a handle), `side` 60, `up` 10, `back` 60, `engage` 800 (0: never), `leash` 1400 |

Enemies: the player (team 1, rebel), placed objects (`world.spawned`) of the other team, and `ai.target`s of the other
side. A craft's team is `world.info`'s (else `opts.team` "rebel" / "imperial", else imperial). Every brain also takes
`speed` (0: its cruise) and `min_alt` (goals are kept this high over the ground, default 60; attack runs dive lower).

ctx, the brain's view (the same table every think): `handle`, `name`, `opts`, `mem` (its own table for this craft),
`dt`, `time` (s since `ai.use`), `self` (`ai.state` this think), `team`; and `steer_to(x, y, z [, low])`,
`straight()`, `circle(x, y, z, r)`, `speed(s)`, `fire(on [, rate])`, `game_fire(on)`, `evade(style [, o])`,
`where(spec)` (x, y, z or nil), `enemies(x, y, z, range)` (`{ spec, x, y, z, d }`, nearest first), `attack(spec)`
(one think of attack's runs; false when it is gone).

```lua
-- the chase: a TIE runs the "escape" path and dodges while you aim at it
ai.use(tie, "evade", { path = "escape", style = "both", speed = 160 })
-- a mod's own brain
ai.define("orbit_player", { think = function(ctx)
    local x, y, z = ctx.where("player")
    if x then ctx.circle(x, y + 50, z, 250) end
end })
```

### Shuttles, landers and the cargo drop

`src/runtime/shuttle.cpp`. (thread "Decode the shuttle and its
cargo drop"), decode `API\research\shuttle\SHUTTLE.md`. **Phase 1 added 2026-12-06, confirmed in game.** Phase 2 (zones
that watch objects and run scripts, named ground `ai.target`s) added 2026-12-06, confirmed in game. Phase 3 (`ai.land`,
`ai.takeoff`, `ai.landing`) added 2026-12-06, confirmed in game. Phase 4 (`ai.drop_cargo`) added 2026-12-06, unbuilt.
Test mod `shuttle_test` (Left Ctrl + Left Shift + L: DROPSHIP, LAMBDA, GEAR, WINGS, FLY / STOP, DROP, PARK, ZONE,
ZONE DOES LAND / DROP, TAKE OFF, LAND LAMBDA). Play tests only (2026-12-06). Custom missions
only (originals keep the game's own shuttles).

The two Imperial landers have `_custom` copies (`world.spawn{class = ..., custom = true}`): **`atst_lander_custom`**
(0xA2, the AT-ST dropship, carries the cargo box) and **`lander_custom`** (0xA1). The copy keeps the game's model, gear,
engine hum, dust, damage, the AT-ST lander's hover (32 over the ground) and its box, but its landing script (fly the
path, brake, land, drop, take off) never runs. With nobody flying it, it hovers where it is; `ai.control` flies it (it
has no mover, so the engine flies it directly, as a flight group's leader: `ai.steer_to`, `ai.speed`).

| Function | What it does |
|---|---|
| `lander.gear(h, t [, instant])` | A lander's gear / legs (`_custom`, or since 2026-12-09 the game's own 0xA1 / 0xA2 placed as it is: taken on, its landing script off; unbuilt): `1` flight pose, `0` landed. Eases at the game's 0.5 a second, unless `instant`. `true`, or `false, why`. |
| `lander.drop(h [, {x, y, z}])` | The AT-ST lander lets go of its box (the game's own `DropCargo`): the box keeps half its speed (2026-12-16: or half the velocity given, for a lander riding a path, whose own velocity stays 0; unbuilt), falls (gravity 200), lands and its doors open over 1 s. Nothing comes out by itself (in the game the cargo is a held-back record): spawn it with `world.spawn` when `lander.box_state(box).open`. `true`, or `false, why` (`"it has no box (already dropped)"`). |
| `lander.box(h)` | The AT-ST lander's box handle while it carries it, or `nil`. Keep it: `lander.box_state` takes it after the drop too. |
| `lander.box_state(box)` | `{ carried, falling, landed, door = 0..1, open, x, y, z }`, or `nil` (gone, or not one of our landers' boxes). |
| `lander.state(h)` | `{ gear, gear_target, box, class, parked }` of a lander (`_custom` or, since 2026-12-09, the game's own: unbuilt), or `nil`. |
| `ai.wings(h, open [, instant])` | Wings the game moves (the Lambda shuttle 0x75, AI X-wings and B-wings): the game's own `WingsOpen?` / `WingsClose?`, with their sound, holding the craft slow while they move. `ai.wings(h)` returns `now, target` (0 folded .. 1 open). `true`, or `false, why`. |
| `ai.park(h [, on, {height}])` | On the ground at its spot (its heading kept, level), stopped, then asleep (as `world.set_asleep`) once its wings / gear have finished moving. Takes it from `ai.control`. `height`: its middle over the ground (a lander 32, as the game's hovers; others 8). `ai.park(h, false)`: awake again where it is. `true`, or `false, why`. |
| `ai.land(h, spot [, {time, height, hover, speed, wings, within, surface}])` | A landing for any craft (phase 3, 2026-12-06): it sets down on whatever stands at the spot (2026-12-08: a landing platform, a roof: a collision ray down, `worldspawn::surfaceHeight`, and the placed props' own model boxes (`model_bounds.cpp`: the model's vertices from its `_ge` on the disc); else the ground), or on `surface` (a world y, 2026-12-08: the cutscene LAND's SET HEIGHT; `ai.drop_cargo` passes it on); `within` (2026-12-08) = seconds: all of it in that long, the descent its last 35% (1.5-4 s), the curve timed to fit (the cutscene LAND passes its bar). From where it is it rides a smooth curve (a Bezier leaving along its nose, coming in level) to `hover` (60) over `spot` at `speed` (default its own, 60-400), slowing over the last 1.5 s; then its landing pose (gear down / wings folded, unless `wings = false`) and the ship-swap pickup's spin down onto the spot (position lerp and turn slerp by e = sin(t / time x pi / 2), as the game's LandUpdate?, `time` 3 s), the descent eased in and out with a slow sway, a small nose-up flare and a damped dip on its gear at touchdown (smoothing added 2026-12-06), holds 0.9 s, then is parked (`ai.park`). So a zone and its target can sit anywhere: no lining up by hand. `spot`: an `ai.target`'s name or id (its x, z and yaw), or `{x, z [, yaw]}` (no yaw: it keeps its heading). `height` as `ai.park`. Stops its brain and path; `ai.control` during it cancels it. `true`, or `false, why`. Added 2026-12-06. |
| `ai.takeoff(h [, {height, time, forward, turn, wings}])` | Unparked and awake, up `height` (150) and `forward` (80) along its heading over `time` (3 s), eased in and out, its nose dipping a little as it starts forward, its flight pose at the start unless `wings = false` (gear up / wings open, game landers too). `turn` (degrees, + right; 2026-12-09, unbuilt): it turns that much on the way up, ending level. 2026-12-09 (unbuilt): `ai.land`'s curve banks into its turns (up to ~30 degrees). Then a lander hovers there; fly on with `ai.control` / `ai.use`. `true`, or `false, why`. Added 2026-12-06. |
| `ai.landing(h)` | `"landing"`, `"taking_off"`, `"parked"` or `nil`. |
| `ai.drop_cargo(h, spot [, opts])` | The game's AT-ST drop for custom missions (phase 4): lands on `spot` as `ai.land` does, drops its box (an AT-ST dropship 0xA2; a craft with no box puts the cargo beside it after 1 s), and when the box's doors are open the cargo is made there (`world.spawn`, awake, on the ground, facing the spot's way, side by side when more than one). Then (unless `leave = false`) it waits `wait` s and takes off; `then(h)` runs once it is up (none: it hovers). opts: `cargo` a class or a list of classes (default `0x9C`, an AT-ST), `side` (`"imperial"`), `wait` 2, `leave` true, `then`, `done(handles)` when the cargo is made, and `time`, `height`, `hover`, `speed` as `ai.land`. Lua (a 0.1 s timer of the calling mod). `true`, or `false, why`. Added 2026-12-06, unbuilt. |
| `cargo.on_dropped(fn(handles, ship, spot))` / `cargo.off_dropped(id)` | Dropped cargo stands where it came out (its own AI, no orders) until a script takes it (2026-12-06): `cargo.dropped(handles, ship, spot)` fires once all of an `ai.drop_cargo`'s cargo is made, and runs every `cargo.on_dropped` function (`spot`: the target's name or id). `on_dropped` returns an id for `off_dropped`. Added 2026-12-06, unbuilt. |
| `ai.drop_state(h)` | `"landing"`, `"dropping"`, `"unloading"`, `"cargo"`, `"leaving"` (`ai.drop_cargo`), `"flyby"`, `"falling"`, `"cargo"` (`ai.flyby_drop`), or `nil` (no drop running). |
| `ai.flyby_drop(h, spot [, opts])` | Rebel Strike's mid-air drop (API\research\shuttle\RS-FLYBY-DROP.md): it never stops. A curve from where it is, diving onto a line across `spot` (along the spot's yaw, else straight on from where it is), braking (linear in distance, `lead` s of cruise long) to `slow` x cruise right at the spot, bottoming out level there (a U-shaped swoop: braking starts `dive` above the drop height) with its nose flared up and legs down, the box let go `height` over the spot while still moving (the game's DropCargo; the box keeps half the ship's speed and falls with the game's gravity 200, so it lands a little past the spot), then speeding back up over `leave_time + return_time`, nose dipping `leave` degrees, climbing `climb` over `exit`, banking into its turns. The cargo is made where the box lands once its doors are open (no box: on the spot 1.5 s after the release), then `done` and `cargo.dropped` as `ai.drop_cargo`. At the end of the track `then(h)` (none: it hovers there). opts, all optional and easy to tune (defaults from RS on-foot Hoth L_06/01, where 3 dropships drop side by side 0.4-0.6 s apart): `height` 110 (the ship; its box hangs ~30 below), `speed` (cruise; default its own, else 500), `slow` 0.3, `lead` 3, `dive` 400, `flare` 20, `leave` 10, `leave_time` 3, `return_time` 5, `climb` 1000, `exit` 2200, and `cargo`, `side`, `done` as `ai.drop_cargo`. `spot`: a target's name / id or `{x, z [, yaw]}`. `true`, or `false, why`. Added 2026-12-06, unbuilt. |
| `ai.flyby_stage(h)` | A running fly-by: `"approach"`, `"brake"`, `"leave"` (after the release), or `nil`. `ai.landing(h)` says `"flyby"` while one runs. |
| `ai.land_wings(h, "up" / "down")` | Also the global `landWings`. The craft's landing pose: `"up"` = Lambda wings folded, lander gear down, X-wing S-foils closed; `"down"` = flight pose. `true`, or `false, why` (`"it has no wings or gear to move"`). |

`ai.control` also flies any other craft whose AI has no mover (a lone placed fighter) directly now, instead of
refusing it (2026-12-06, with this phase).

## Spline paths

Added 2026-12-03 (thread "Test a spline path"); paths, riders and point editing ✅ confirmed 2026-12-03; named paths, whole-path moving and saving in level.json added the same day, 🟡 untested. Code: `src/runtime/spline_path.cpp`.
The first piece of the cutscene editor plan's shared spline / rail system (`API\research\cutscene-editor\CUTSCENE-EDITOR.md`,
phase 2). A path is a list of points with a smooth curve through every one of them (centripetal Catmull-Rom: it bends
through the points and never loops or overshoots between close ones). **Anything can ride it** (2026-12-03): any
object `world.spawn` made (ships, asteroids and rocks, walkers, props) or the camera. Riders move at a steady speed
along the curve (by its length, not by point), face along it and bank into turns (objects), or keep their own turn
(`face = false`: rocks tumbling with `world.turn`). Paths are drawn while the free camera is on (not while the camera
rides one): a thick amber curve, arrows at the ends pointing the way riders go (a loop: at the start and half way), the
points numbered (the first green, the last red). Paths and riders go when the mission ends and on Ctrl+R.

**Saved with the level** (custom levels): `level.save()` writes every path into level.json's `"paths"`, and the level's
start loads them back before `level_start`, so a level's scripts use them by name at once:
`path.follow(handle, "xwing2")`. The level editor's PATHS list names them.

```json
"paths": {
  "xwing2": { "group": "level", "closed": false, "points": [[0, 300, 0], [800, 350, 400], [0, 250, 800]] },
  "xwing2_in": { "group": "level", "closed": false, "next": "xwing2", "points": [[0, 300, 2000], [0, 300, 900]] }
}
```

The game's own paths (type-3 level records the walkers and movers follow with AiMoveStep? 7FCE54F8) are not used: they
belong to the mission's record table. Reading one into a `path` is a later step.

| Function | What it does |
|---|---|
| `path.record{ id = placed id \| object = handle, craft, group, stop_key }` | **REC PATH** (2026-12-20, built; live line + bottom REC line installed, unbuilt): fly a new path. Only in a custom level's edit mode, no PLAY SCENE or cutscene running. A test flight starts from the placed ship's exact pose as its craft (the ship is out of the play meanwhile and comes back after; it and its tracks are left as they were), or with no `id` / `object` from the editor view's place and heading as the level's craft; `craft` (optional) picks another (a craft name / number or variant id such as `"tie_bomber"`). 3-2-1 with the world held, then the world plays as a test flight (no scene, no mission graph, no damage) while you fly; a blinking red REC, the seconds and "PRESS <stop_key> TO STOP" (`stop_key` optional, default `"End"`) show at the bottom middle, and the line flown so far (orange) with the nodes it would make (white dots) is drawn in the view as you fly. It ends on `path.stop_recording()` (the editor's End), the test flight stopping or a crash. The flight becomes a new path `rec_<ship>_N` (from the view: `rec_flight_N`) in `group` (`"level"` default, or `"cutscene"`): only its line (no roll, no timing, no shots): a node every 500 units on straights, sooner where the heading has turned about 24 degrees since the last node (never closer than 60), and the last place; over 256 nodes the spacing doubles until it fits. Riders and cutscene MOVE events use it like any path, SAVE keeps it. Level editor: PATHS panel **REC PATH** (or End while the panel is open), any editor mode; the new path is picked after it. `true`, or `false, why` |
| `path.stop_recording()` | Ends the REC PATH flight running (on the next frame; what was flown is kept). `true` if one ran |
| `path.is_recording()` | `true` from `path.record` until its flight ends (start, countdown, flying) |
| `path.last_recorded()` | The name of the path the last REC PATH made, or `nil` (none yet, or it is gone) |
| `path.new(name [, points])` | A new path (or empties one) with these points (`{ {x, y, z}, ... }`, optional). Up to 64 paths. `true`, or `false, why` |
| `path.add(name, {x, y, z} [, at])` | Adds a point at the end (or before point `at`); makes the path if there is none. Returns its number, or `nil, why`. Up to 256 points |
| `path.set_point(name, i, {x, y, z})` / `path.remove_point(name [, i])` | Moves / removes point `i` (no `i`: the last one). `true`, or `false, why` |
| `path.points(name)` | `{ {x, y, z}, ... }`, or `nil` (no such path) |
| `path.clear(name)` / `path.delete(name)` | Removes every point / the path itself (its riders stop) |
| `path.list()` | `{ {name, points, length, closed, shown, group}, ... }` |
| `path.group(name [, group])` | The editor mode the path belongs to: `"level"` (default) or `"cutscene"` (any short word works). A group starting with `_` is a script's own helper path: `level.save()` leaves it out (2026-12-15). Returns it |
| `path.set_view([group \| false])` | Only that group's paths are drawn and picked by the free camera (`false`: all). The level editor sets it with its mode, so level edit's paths and the cutscene editor's stay apart (2026-12-03). Returns the group shown, or `nil` |
| `path.closed(name [, on])` | A loop: the curve comes back from the last point to the first (3 points or more) |
| `path.next(name [, next])` | NEXT PATH (2026-12-11): the path a rider goes on along when it reaches the end of this open path, from that path's point nearest the end (a LOOP path: round and round, the way into a circling loop). `""` takes it off; not the path itself. Returns the name, `nil` (none or no such path) or `false` (no path `next`). Placed objects attached to a path and `path.follow` riders both hand on (a `loop` rider too, instead of starting over); the camera doesn't. `path.list()` rows carry `next`; saved as `"next"` in level.json. The editor's PATHS panel: NEXT PATH (click cycles the mode's other paths, then NONE); the list shows `> NAME`. Renaming the next path keeps the link, deleting it drops it. Added 2026-12-11, unbuilt |
| `path.show(name [, on])` | Drawn while the free camera is on (default on) |
| `path.length(name)` | Its length in world units |
| `path.at(name, distance)` | `{x, y, z, yaw, pitch, dx, dy, dz}`: the place that far along it (wraps on a loop, else clamped) and its direction |
| `path.follow(target, name [, opts])` | `target` (a `world.spawn` handle, or `"camera"`) rides the path. `true`, or `false, why`. A target already riding a path switches to this one |
| `path.stop([target])` | That rider stops where it is (the camera goes back to the free camera or the game); no target: every rider |
| `path.set_speed(target, speed)` | Changes a rider's speed on the fly |
| `path.followers()` | `{ {target, path, distance, speed, waiting}, ... }` (`target`: the handle or `"camera"`; `waiting`: seconds left on a `"wait"` point, 2026-12-23) |
| `path.set_edit([on])` | Editing with the mouse (below), on / off; returns whether it is on. Off: the free camera's clicks go to the objects as before |
| `path.set_drop([name \| false])` | Click drop mode: each click that misses the points and the curve adds a point to that path where the pointer meets the ground (`path.get_drop_height` over it; no ground there: as far off as the path's last point). `false` ends it. Returns the path, or `nil` |
| `path.set_drop_height([h])` | How high over the ground a dropped point sits (default 30) |
| `path.get_selected()` | `{path, point}`, `{path, segment}` (segment n runs from point n to n + 1) or `{path, whole = true}`, or `nil` |
| `path.get_hovered()` | `{path, point}` or `{path, segment}` (1-based) of the shown path under the pointer now (the free camera on), or `nil`. The level editor's right-click menu uses it (ADD TRAIN on a path). Added 2026-12-15 |
| `path.get_picked()` | A count that grows each time a click picks a shown path's point or curve while path editing is off (the point or curve becomes `path.get_selected()`; the level editor opens PATHS on it). Hovering lights them up |
| `path.set_selected(name, point)` / `path.set_selected(name)` / `path.set_selected(nil)` | Selects a point / the whole path (dragging its curve or G moves it all) / nothing |
| `path.grab(name)` | Selects the whole path and moves it with the pointer, as G does (X / Y / Z axis, left click or Enter keeps, right click or Esc puts it back). Needs `path.set_edit(true)`. `true`, or `false, why` |
| `path.attach(target, name [, speed])` / `path.attach(target, nil)` | A `world.spawn` object (its handle, or its address as `camera.get_selected()` gives it) follows that path / none (also `world.spawn { follow_path = "name", follow_speed = n }`, and the editor: drop an object on a path's start node). In a custom level's edit mode it sits on the path's start facing along it until Play; otherwise (Play, any mission) it rides the path once (a loop goes round). Its speed: `speed` when given, else its class's own (an AI fighter with a player version flies at that craft's `MaxSpeed`, X-wing 197; other AI fighters 200; things that don't fly 200). Kept through Play / Stop. `true`, or `false, why`. Added 2026-12-03, untested |
| `path.attach_speed(target [, speed])` | Its own speed on its path; none or 0: its class's again |
| `path.attached(target)` | `{path, speed, own_speed}` or `nil`: the path it follows, its own speed (`nil`: it uses its class's) and its class's speed (`nil`: it doesn't fly) |
| `path.set_action(name, i, type [, value])` | What riders do from point `i` to the next one (2026-12-07, 🟡 unbuilt): `"roll"` = `value` full barrel rolls round the nose over that stretch (1-10, default 1), `"speed"` = `value` times their speed from that point on, eased in over about a second (0.1-100, default 2; 1 = normal again: the rider's own path speed), `"hyperspace"` = reaching that point it leaves the path and flies straight on the way it faces: it slows for 0.7 s, stretches along its nose and leaves at `value` times its speed (5-500, default 80), the effect file `objects\effects\hyperspace.json` plays at 1 s, and 30000 away (or after 6 s) it is hidden and its ride ends (no path point needs to go off the map), `"wait"` (2026-12-23, BUGS 2.230) = reaching that point it stops there for `value` seconds (0.1-600, default 3), then rides on: walkers too (a walker stands and its guns keep firing), a wait on an open path's last point runs before the ride ends or NEXT PATH takes it on, and on a loop it comes every lap, `nil` = none. The camera rolls too; ground units (walkers) ignore roll and speed. Saved with the path in level.json (`"actions": [[i, type, value], ...]`). `true`, or `false` and why. Level editor: PATHS panel, click a point: POINT n ACTION |
| `path.actions(name)` | `{ [i] = {type, value}, ... }` for the points that have one (`nil`: no such path) |
| `path.rename(old, new)` | A new name (1 - 64 characters, not taken); its riders, click drop and the selection go with it. `true`, or `false, why` |
| `path.add_mid(name, segment)` | Adds a point on the curve half way along that segment and selects it (the curve now runs through 3 points there). Returns its number, or `nil, why` |

`opts` for `path.follow`:

| Field | What | Default |
|---|---|---|
| `speed` | World units a second (negative rides backwards, facing backwards) | 200 |
| `start` | Distance along the path to start at (space a stream of objects out with it) | 0 |
| `loop` | An open path starts over at the end; a loop goes round. `false`: it stops at the end | `true` |
| `face` | Nose along the curve. `false`: its place only (it keeps its own turn) | `true` |
| `bank` | How much it tips into turns (0 none, 1 a flyer's, up to 4) | 1 objects, 0 camera |
| `fov` | Camera only: field of view in degrees (0 = the game's) | 0 |
| `done` | Called when it reaches the end of an open path with `loop = false` | none |
| `hold` | An object rides asleep (its own update, AI and moves, can't steer it off the curve; it is still drawn). `path.stop` wakes it again; at the end of an open path it stays still and asleep. `false`: it stays awake (it fights the path). Added 2026-12-03, untested | `true` |
| `ground` | A ground unit (walker, tank, the Maw train's cars) walks the path on the ground under it at its own speed. `false`: it rides the curve's own heights at `speed`, as a flyer does (a train on its rails; 2026-12-15) | `true` |

Editing with the mouse (`path.set_edit(true)`, the level editor's PATHS mode; added 2026-12-03, untested). Paths take the
free camera's pointer before the objects do: a click on a point selects it (amber ring), dragging it or G moves it
like an object (on the view's plane; X / Y / Z lock an axis, left click or Enter keeps, right click or Esc puts it back);
a click on the curve selects that segment (yellow), for `path.add_mid`. A whole selected path (`path.set_selected(name)`, the
editor's list) is drawn yellow: dragging its curve or G moves every point together. In click drop mode a click elsewhere adds a
point. A click on nothing deselects and goes on to the objects. Code: `splinepath::edit`, called from `editcam::draw`.

A rider rides asleep (`hold`, default true; 2026-12-03, after a blockade runner woken by PLAY flew its own moves
instead of the path), so its AI and guns stay quiet while it rides. Path attachments (`path.attach`, the editor) always
ride this way. With `hold = false` it stays awake and its own AI fights the path. The camera rides
on top of whoever holds the camera (the free camera too) and gives it back when it stops.

```lua
-- an X-wing flying a loop round three points, and the camera riding behind it
path.new("loop", { {x = 0, y = 300, z = 0}, {x = 800, y = 350, z = 400}, {x = 0, y = 250, z = 800} })
path.closed("loop", true)
world.spawn { class = friendly_ships.XWING, x = 0, y = 300, z = 0, done = function(h)
    if h then path.follow(h, "loop", { speed = 250 }) end
end }
path.follow("camera", "loop", { speed = 250, start = -150 })   -- (150 behind it)
```

The level editor's **PATHS** button (level edit and the cutscene editor each have
one) opens the paths panel on the left (the GUI design, API\Level Editor GUI Design\Menu Bar\paths_gui.txt, 2026-12-05).
It shows only the paths made in that mode. ADD makes a path (`path_1`, `path_2`, ...) and from then on every click
that misses the points and the curve adds a point to it (click drop, on while the panel is open). With a path picked:
NAME (a text field: letters, digits and `_`, the name scripts use), DEL (the clicked point, else the last; the last one
gone, the path goes too), LOOP (2 points or more; a loop needs 3), MID (only after clicking the curve: a point half way
along that part), MOVE (`path.grab`) and DELETE (more than 2 points), TEST (SHIP: an X-wing flies it; ASTEROIDS: 8 drift
along it, tumbling; RIDE: the camera rides it; STOP). The list box under the panel lists the mode's paths with their
points, LOOP and how many placed objects follow each; a click picks one and swings the camera to look at it. While the
panel is open the paths take the clicks first: drag a point (or G) to move it. Clicking another path's point or curve
makes that path the current one. The editor's own SAVE writes the paths.

**Attaching objects** (2026-12-03, untested): while the free camera moves an object (drag or G, any mode), every
path's start node shows a green ring; over one it grows and says `LET GO: FOLLOW <NAME>`, and letting go there attaches
the object (`path.attach`): it jumps onto the start, facing along the path, and PLAY sets it riding. Dropping an
attached object anywhere else lets go of the path. Right-click an object > SPAWN PATH makes a path at it and attaches it. The start node says how many objects follow it. A selected object that follows a path gets a PATH SPEED button (bottom
right, beside EDIT STATS): a speed field (empty = its own), USE ITS OWN SPEED, LET GO OF <PATH>. `level.save()` keeps
each placed object's path and speed (level.json `"objects"`, 2026-12-08).

## Flight groups of placed objects

An empty controller (a green diamond in the level editor, UNITS > FLIGHT GROUP) that placed objects are tagged to
(`group_ctrl.cpp`; 2026-12-08). A tagged object keeps where it stands relative to the controller, so a convoy can be
laid out by hand and then moved, turned or flown as one. Members are named by their placed ids, so they stay tagged
through PLAY / STOP and in a saved level (level.json `"groups"`). Not the game's OBJflock (FLOCK, `world.spawn` class 0x87).

- Edit mode: moving or turning the controller (drag, G with X / Y / Z, R round its up axis) carries the members; a member
  moved on its own keeps its new spot in the group.
- Play (TEST FLIGHT, REAL PLAY, PLAY SCENE, a played mission): the controller rides its `path` at `speed` (a loop goes
  round, an open path stops at its end; no path: it stays). Members are held (awake, so their engines sound; pinned where the group puts them, AI guns silent; 2026-12-08, before: asleep) and follow: `"strict"` locked to it,
  `"loose"` each flying after its own spot (2026-12-08): one behind the controller has its spot that far back along
  the way the controller came, so it turns where the controller turned, nose along its own way, banking into turns (60
  degrees at most), floating a little and never far behind (`loose` 0..1: more lag, slower turns, more float); a
  cutscene's scrub puts them on those spots along the MOVE's path. A tagged flight group (OBJflock): each of its fighters flies
  after its own spot in the formation the same way (its own lag, turns, bank and float); STRICT: they keep their
  places round it. `ground = true` keeps them on the ground, level.
  STOP puts the controller back where it was placed.
- A member that rides a spline path of its own (dropped on a path start) follows its path, not the group.
- A tagged flight group (FLOCK) moves its fighters along by the same step.

| Call | What it does |
|---|---|
| `group.add{name, x, y, z, yaw, path, speed, mode, loose, ground}` | A new empty group; name optional (`group_1`, ...). Returns the name, or nil and why. 32 at most |
| `group.set(name, {name, x, y, z, yaw, path, speed, mode, loose, ground, volume})` | Changes it (`name`: renames; `path = ""`: none; `mode` `"strict"` / `"loose"`; `volume` 0..2: its members' 3D sounds, 1 = the game's, times each one's EDIT STATS `Volume`; saved). true, or false and why |
| `group.get(name)` | `{name, x, y, z, yaw, path, speed, mode, loose, ground, members = {placed ids}}` or nil |
| `group.list()` | Every group, as `group.get` gives them |
| `group.remove(name)` | Deletes it; its members stay where they are |
| `group.tag(name, handle or object)` | Tags a placed object (out of any other group first), where it stands now. true, or false and why. 64 per group |
| `group.untag(handle or object)` | Takes it out of its group. true if it was in one |
| `group.release(handle or object[, on])` | In play: lets a member go of its group (`on`, default `true`: not held or pinned on its spot, its own AI flies it, a script such as DEFEND drives it; it stays a member, saved as one) or back in it (`false`), as a cutscene's WAKE does. A cutscene ending puts every one back. true if it is in a group. Added 2026-12-10 (DEFEND), unbuilt |
| `group.of(handle or object)` | The name of its group, or nil |
| `group.set_selected(name or nil)`, `group.get_selected()` | The editor's selected group |
| `group.get_picked()` | A count that grows with each click on a diamond (the level editor opens FLIGHT GROUP on it). The diamond under the pointer lights up |
| `group.show(on)` | Drawn and clickable in the editor view (the level editor turns it on in level edit) |

## Trigger zones

Boxes in the world that start scripted events when the player flies into or out of them (2026-12-05): out of
bounds, "Death Star fire" that kills on the spot, "send these TIEs after you", or anything a level's script does.
Since 2026-12-06 (shuttle plan phase 2, confirmed) a zone can also watch objects (`who`) and name a `script` to run:
zones never animate anything themselves, the script does (e.g. a shuttle lands on the zone's `target`, an
`ai.target` named there).
A zone is an axis-aligned box (scaled, never turned) with a name, an `action` and a `target` that scripts read; the
engine only says who went in or out (src\runtime\trigger_zones.cpp). Zones live until the mission ends; PLAY SCENE,
FLY, STOP and Ctrl+R keep them. `level.save()` writes them to level.json `"triggers"` (name, pos, size, action, target, script, who; a watched object by its placed id) and the level's start puts them back before its scripts run (2026-12-08, unbuilt).

| Call | What it does |
|---|---|
| `trigger.add{name, x, y, z, sx, sy, sz, action, target, who, script}` | Makes a zone: middle `x, y, z`, full sizes `sx, sy, sz` (default 600 x 300 x 600, 10 at least), `action` (default `"script"`), `target` (default `""`; for a landing: an `ai.target`'s name). `who`: what it watches, `"player"` (default), `"any"` (the player and every placed / `world.spawn` object), a handle, or `{ class = n }`. `script`: a `trigger.script` name run on enter / leave (default `""` none). `name`: letters, digits and `_`, 1-32 (default `trigger_1`, `trigger_2`, ...). Returns the name, or `nil, why`. Up to 64 zones |
| `trigger.set(name, {x, y, z, sx, sy, sz, action, target, who, script})` | Changes any of those. `true`, or `false, why` |
| `trigger.get(name)` | `{ name, x, y, z, sx, sy, sz, action, target, who, script, inside, objects }` (`inside`: the player is in it now; `objects`: handles of the watched objects in it now), or `nil` |
| `trigger.list()` | Every zone, as `trigger.get` gives them |
| `trigger.remove(name)` / `trigger.rename(from, to)` | Deletes / renames one. `true`, or `false` (`rename`: and why) |
| `trigger.show([on])` | The boxes are drawn with the free camera's view (the level editor turns it on in level edit) |
| `ground = true` (zone field, `trigger.add` / `set` / `get`, saved) | Locked to the ground (2026-12-13, normal rebuild, untested): its middle stays on the ground under it (half in, half out) however it is moved or stretched, and its footprint is drawn on the ground's contours (a shaded patch with an outline) besides the box. The level editor's ground SURVIVAL WAVE zones use it |
| `trigger.show_only([names])` | Only the zones named in the list are drawn and take clicks (the others still fire); `nil`: every zone again. With no argument: the list, or `nil`. Cleared when the mission ends. The level editor's WAVES drop-down (play bar, challenge maps) uses it (2026-12-13, normal rebuild, untested) |
| `trigger.set_edit([on])` | The boxes take the free camera's clicks: a click on a box selects it, dragging it moves it across the view, dragging one of the selected box's six face handles stretches it along that axis (the other face stays). Off: nothing selected |
| (picking zones, 2026-12-10) | With `trigger.get_edit` on too, a zone is picked by its **edges** (within 8 pixels; the edge under the pointer lights the box up), no longer anywhere inside it ("if I have a zone inside a box, I cant select anything"): a zone inside another and the objects inside a box take their clicks. Each box is drawn in its action's `trigger.set_styles` colour (the level editor: its group's, 2026-12-17) and the label over a box reads `NAME - LABEL` (`NAME - ACTION` without a style). The level editor's WAVE TARGET / GO TO and SEND WAVE's SENDS pick in the world: click the button, then the object / the zone's edge (FROM THE LIST: a list instead). Unbuilt |
| `trigger.get_selected()` / `trigger.set_selected(name or nil)` | The selected zone's name, or `nil` |
| `trigger.get_picked()` | A count that grows each time a click on a shown box's edge picks it while `trigger.get_edit` is off (it becomes `trigger.get_selected()`; the level editor opens TRIGGERS on it). Edges light up under the pointer; clicks inside a box still go to the objects |
| `trigger.script(name, fn)` | Registers a script zones can name: `fn(zone, who, what)`, `who` a handle or `"player"`, `what` `"enter"` / `"leave"`. `trigger.script(name, nil)` removes it; Ctrl+R clears them (mods register again). Read the zone with `trigger.get(zone)` and its spot with `ai.find_target(trigger.get(zone).target)`. Added 2026-12-06 |
| `trigger.scripts()` | The registered script names |
| `trigger.set_styles{ [action] = { r, g, b [, label = "..."] }, ... }` / `trigger.get_styles()` | (2026-12-17) How a tool draws zones of each `action`: colour (0-255) and the label over the box (`NAME - LABEL`; none: the action's id in capitals). Replaces every style; `nil` clears them (cyan, the id). The level editor sets its five groups' colours with it (zone_groups.lua). Kept through levels |

| Event | Arguments | When |
|---|---|---|
| `"trigger"` | `name`, `"enter"` or `"leave"` [, `handle`] | The player's craft (its middle) went into or out of a zone, while flying (not in a custom level's edit mode). For a watched object (its origin) the third value is its handle (none for the player). Watched objects: while flying or in the editor's PLAY SCENE, never in plain edit mode (2026-12-06). An object that is removed while inside just drops out, no `"leave"` |

**Groups** (2026-12-17, level_editor\zone_groups.lua): the level editor sorts the actions into five groups, each with its colour (`trigger.set_styles`), its button at the top of the TRIGGERS panel and its SHOW choice on the view bar: **SPAWNER** red (`spawner`, `flyby`, `wave`, `send_wave`, `survival`, `attack`), **EVENT** blue (`script`, `respawn`, `train`), **SOUND** pink (`sound`, `music`), **ACTION** green (`craft_action`; the removed shuttle actions show here as BROKEN), **ENV** amber (`flak`, `ceiling`, `out_of_bounds`, `kill`, `stay_low`). What is saved is still the action, so older levels load as they were.

`flyby` (AMBIENT FLYBYS, 2026-12-17; leveleditor\scripts\triggers.lua): while the player is inside, flight groups keep appearing near them in formation, pass them with a few random bursts, then climb or peel away and are removed once out of the camera's sight ([Ambient flybys](#ambient-flybys-coreflyby)). Target `"side=enemy,kind=0,group=3,every=8,max=2,fire=1"` (`flyby.decode` / `flyby.encode`).

`ceiling` (FLIGHT CEILING, 2026-12-17; leveleditor\scripts\triggers.lua): while the player's craft is over the zone's box (its x / z, any height), the box's top is a flight ceiling (`player.set_ceiling`; the lowest one when over several). No target.

`weather` (WEATHER, 2026-12-17; leveleditor\scripts\triggers.lua, ENV group): each time the player flies in, the weather changes to the zone's preset (`core.weather`, [Action scripts](#action-scripts-coreactions)): RAIN or SNOW, NONE (clears: what falls fades out, then stops), LIGHT, MEDIUM or HEAVY, fading over FADE seconds. It stays after they fly out. Target `"type@amount@fade"` (`"rain@heavy@3"`, `"snow@none@5"`; `weather.encode` / `weather.decode`). The TRIGGERS panel: TYPE (click: the other), AMOUNT (four buttons), FADE (0-30 s).

`destroy` (DESTROY OBJECTS, 2026-12-17; leveleditor\scripts\triggers.lua, ACTION group): the first time the player flies in (once a play), placed objects or parts of them are destroyed (`core.destroy`, [Action scripts](#action-scripts-coreactions)). `target` `"targets@delay@explosion"`, e.g. `"12/15:shields@2@1"` (#12 whole and #15's shield domes after 2 s; explosion 0: removed quietly). The level editor's panel picks them by clicking objects (a Star Destroyer's dome clicked: just that dome) or from a list, a part per object (only the parts it has), DELAY and EXPLOSION; the zone is BROKEN when none of its objects is left.

`craft_action` (RUN ACTION SCRIPT, 2026-12-16; leveleditor\scripts\triggers.lua): the player flying in runs a placed craft's action script: `target` `"id:<placed id>@<order>[#<times>]"` (`#n`, 2026-12-17: at most n times a play; none: every time), order `takeoff` (default) / `land` / `toggle` (LAND / TAKE OFF) or `drop` (a DROP set to WAIT FOR CALL). The TRIGGERS panel: CRAFT (left-click a craft with an action script, then click it), ACTION. It replaced the shuttle zones `land`, `drop_cargo`, `flyby_drop`, `land_takeoff` and `takeoff` (removed 2026-12-16: a saved zone that still has one does nothing and logs it once; the panel shows it as a BROKEN ACTION zone).

`spawner` (ENDLESS TIES, 2026-12-09; leveleditor\scripts\triggers.lua): while the player is inside, groups of TIEs keep coming and go after the player ([Endless spawners](#endless-spawners-corespawner)). The zone's `target` holds the settings, `"craft=35,group=3,every=2,max=4,despawn=6000,dist=3000[,total=n][,chase=kind][,px=x,py=y,pz=z]"` (`spawner.decode` / `spawner.encode`). The TRIGGERS panel: CRAFT, GROUP, EVERY, MAX GROUPS, DISTANCE, DESPAWN; **TOTAL GROUPS** (`total`: groups in all, then the wave is over; 0 = endless); **CHASE** (`chase`, click to cycle): PLAYER (dimmed), TRANSPORT (0x67), BLOCKADE RUNNER (0x66), FRIGATE (0x65), ANY (any of the three). Raid on Bakura's transport chase: each new group goes for the nearest live ship of that kind, at most 2 groups at once, the rest for the player; when its ship is destroyed a group goes for the next one, and when none is left, for the player (an older zone's `tid=` is ignored: PLAYER); **SPAWN AT** (`px`/`py`/`pz`): AROUND YOU (behind or beside the player, DISTANCE away) or a fixed POINT, set 600 ahead of the free camera (SPOT: MOVE HERE moves it). Off states (CHASE: PLAYER, SPAWN AT: AROUND YOU) are dimmed; on, the button is the normal orange. Leaving the zone stops new groups; the ones up keep chasing until shot down or past DESPAWN. Red boxes (SPAWNER).

`flak` STYLE SPACE (2026-12-15; leveleditor\scripts\triggers.lua, research `API\research\space-flak`): a FLAK zone's target `"rate@space"` (the editor's STYLE row: HOTH / SPACE). Instead of Hoth's black puffs round a player inside, the space battles' quiet fiery bursts (the effect file `space_flak`: the level effects object's ExplosionSmallSound, size 5 + 0..40) go off all through the box, denser in the middle, `rate` a second (1-150, default 40; Endor's cloud is about 120), while the player (or a cutscene's camera) is within 5000 of the box. Put it round a Star Destroyer for Razor Rendezvous' flak near the ship. Plain `"rate"` stays the HOTH style.

`stay_low` (STAY LOW, 2026-12-15; leveleditor\scripts\triggers.lua): the Death Star trench's "Stay low" (research `API\research\trench-run`): while the player is inside, a hidden gun fires a bolt at them every EVERY seconds (default 0.25) from 50 units behind them (their nose turned 5-15° to a side and 10° down), aimed where they will be, at 1500 a second, DAMAGE each (default 50): it can't be dodged or destroyed, only left. Nobody's bolt (`weapon.shoot(0, ...)`) in the player's own side's colour: green for a Rebel player, red for an Imperial one. Target `"damage@seconds"`. Its box shows amber like every ENV zone.

`train` (TRAIN, 2026-12-15; leveleditor\scripts\triggers.lua and train.lua): the first time the player flies in (once a play), a level editor train sets off at the zone's SPEED, or stops when it is 0. Its target is `"path@speed"` (TRAIN picks the train by its path, from the level's trains).

`wave` (WAVE, 2026-12-10; leveleditor\scripts\wave.lua): nothing happens when it is flown into; its box is where a wave of flight groups appears when the wave is **sent** (nothing is there before). Its `target` holds the wave (`require("core.waves")`, `leveleditor\_lib\waves.lua`: `waves.decode(text)` / `waves.encode(t)`), `"rows=35:3:2/38:4:1,order=player,tid=0,to="`: up to 6 rows of CRAFT:FIGHTERS:GROUPS (class, 1-12 fighters a group, 1-20 groups), `order` `"player"` (ATTACK THE PLAYER), `"target"` (ATTACK AN OBJECT: placed object `tid`, then the player when it is gone) or `"goto"` (GO TO A ZONE: they fly to trigger zone `to`, circle its middle for 3 s (wave.lua HOLD), then go after the player; 2026-12-11: before, they circled it for good). The TRIGGERS panel: ROW n (click: the next craft), FIGHTERS, GROUPS, REMOVE ROW, ADD ROW, ORDERS (click to cycle), TARGET (left-click a placed object, then click it) / GO TO (a zone list). Sent by a `send_wave` zone, the mission graph's SEND WAVE, or `require("wave").send(name)` in the level scripts (true, or false and why); each send makes new groups (core.spawner, 0.4 s apart, never culled), the game's AI flies them. `send_wave` (SEND WAVE): the first time the player flies in (once a play) the WAVE zone named in its `target` is sent.

**A battle card's WAVE** (2026-12-24; the level editor's BATTLE CARDS tab; `scripts\battle_when.lua` sends it, `scripts\battle_groups.lua` flies its groups) has `battle=red` or `battle=green` in its `target`, and only then these words, each written only when set. WHEN: `,when=enter` (the player for 0.25 s in the box that reaches `,area=<units>` (2000) to each side of the card, or of `,there=x:y:z`) or `,when=timer` (`,time=<s>` (30) of `cutscene.mission_time()`, or, on a map that has none, of a clock of battle_when.lua's own; counted from the start of the zone's sequence; `,again=1`: every so many seconds, with at most `REPEAT_MAX_GROUPS` (4) of its groups alive) or `,when=event` (`,delay=<s>` (0) after what it waits for: `,onunit=<placed id>` destroyed, with `,hit=1` hit; `,oncard=<zone>` another battle card's ships all destroyed, the first time none is left, never if it didn't come; `,ongoal=<key>` the objective card with that `key` done; nothing: they never come; `scripts\battle_events.lua`); none: there from the start. WHAT IT SETS OFF: `,clips=KIND:MOMENT:WHAT/...` (4 at most; `voice`, `sound`, `music`, `text`; `a` when the first ships arrive, `g` when all are destroyed; a number, a `music.*` name or the words, anything but letters, digits and `_` as `%XX`), each once a play, also without mission events (`scripts\battle_clips.lua`). In scripts of the level editor: `require("wave").is_destroyed(zone)`, `require("objectives").is_done(key)`. WHERE: `order=target,tid=<placed id>` or `order=patrol,...,spot=x:y:z`, else round the card. HOW: `,how=fly` (never shoots or chases), `range` (attacks within 1500, lets go past 2500, returns) or `hunt` (whole map); without it `waves.howOf(w)` gives `hunt` with a WHEN, else `range`. `waves.groupsOf(w)`: how many groups one send makes. On a path: `path=<name>,node=<n>` (the card stands on that point; its groups begin there, 250 apart, and fly on; a closed path goes round, at the end of an open one they circle, a NEXT PATH takes them on). `range` leaves the path for an enemy within 1500 of the group, until it is 2500 from the path, then rejoins at the nearest point; `hunt` rides until one came that near once; an enemy as `tid` is attacked once it is that near.

**On a challenge map** (2026-12-24, not seen in play; `core.wave_battles`): a line of an EVENT, a THEN's EVENT or a LOCKED card can go to a wave: `ons=w:<n>b:` (wave n begins) or `w:<n>c:` (is cleared); decoded `{ wave = "2b" }`, `waves.waveOf(id)` -> 2, `"b"`. A card with no WHEN is there from the start and part of no wave. The ships of a red card that comes with wave n (also through a card it waits for) have to go down before the wave is cleared; not those of a green, ENDLESS or FLY BY card, nor of a JUST FLY one without a THEN that lets it fight. A card that is sure to come yet (`delay`, a chain) is waited for; one that also needs something that may never happen counts once it is there. A card alone makes a wave too (no trigger zone needed). After its wave an ENDLESS card gets nobody new. `cutscene.challenge_wave`'s events are what the lines wait for.

| `core.wave_battles` | |
|---|---|
| `counts(w)` | Do the ships of these settings hold up their wave? |
| `of(n, known)` | Wave n's cards: `{ { name, w, counts, sure }, ... }`; `known`: `{ [number] = true }`, the map's waves |
| `numbers(zones)` | `{ [number] = true }`: the waves with zones (a table by their numbers) and those battle cards make |
| `waves_of(w)` / `any()` | The waves these settings have a line to (nil: none) / is there a battle card with ships on the map? |

**Several causes on one card** (2026-12-24, not seen in play): `,when=enter+timer+event` (two or three, in that order; `waves.has(w, kind)`, `waves.with(w, kind, on)`, `waves.kinds(w)`). The first that happens counts; `,all=1` (`w.all`): every one is needed (ENTER: the player is inside at that moment; the others stay true once they were). `again` only with a TIMER alone. ENDLESS and FLY BY keep to the ENTER's box only with an ENTER alone or with `all` (`waves.staysInside(w)`). An EVENT waits for `w.ons`, a list of up to `waves.MAX_LINES` (4) lines `{ unit | card | goal | any, hit, n }`. One line without a number is written `onunit` / `oncard` / `ongoal` / `hit` as above, else `,ons=u:<placed id>:<how>/c:<zone>:<how>/g:<key>:<how>/a::n<k>`; how: nothing (all destroyed, done), `h` (hit) or `n<k>` (k destroyed: a stack's ships, a flight group's fighters, what an objective card is on). `a::n<k>`: k flying crafts of the player's enemies destroyed by anybody, anywhere, not in cutscenes, from the start of the play or of the running sequence (ships, not groups; `waves.isShip(class)`). `delay` runs from when the EVENT is true. Clips have the moment `n<k>` too (k of its ships destroyed). `require("wave").get_killed(zone)`: how many of all it sent were shot down; `require("objectives").get_lost(key)`: how many of what that card is on are destroyed.

**Units instead of the player** (2026-12-24, not run): an ENTER with `,by=12/13` (`w.who`, placed ids, `waves.MAX_LINES` at most) and `,byn=2` (`w.whoN`, written from 2 on): so many of their ships (a flight group's fighters each one) have to come into its box, not the player. Each counts once it was in it, also with `all=1`; ENDLESS and FLY BY go on while so many are in it (`leveleditor\scripts\arrivals.lua`). `waves.size(w)`: the ships a stack's rows are, `waves.ships(w)` the same or nil without an end.

**An ENTER near a unit, and "when they are gone"** (2026-12-24, not run in the game): `,near=<placed id>` (`w.near`): the box goes along with that unit (a flight group: round each fighter); while it isn't there nobody is in it, `there` is ignored. `,gone=1` (`w.gone`, never with `again`): it goes off once they were in the box and none of them has been in it for 1 s (destroyed counts as gone). Both also with `by`. `arrivals.box(id, hx, hy, hz)` gives such a box, `arrivals.is_in(p, box)` tests a point.

**WHEN cards on red objective cards, areas on units, ALLOWED** (2026-12-24, not run in the game; `core.objectives` fields): `when` = the same WHEN words (`O.readWhen(o)`, `O.writeWhen(o, w)`): a TIME LIMIT, MUST SURVIVE, STAY INSIDE or KEEP OUT counts only from that moment on; `ends=1`: only until then. What was lost before doesn't count, a TIME LIMIT's seconds begin then. `at` = `x:y:z`: where a TIME LIMIT stands in the editor (`O.place(o)`). `on` = a placed id: the area of a REACH, STAY INSIDE or KEEP OUT goes along with that unit, its zone only says how big it is. `losses` on a KEEP OUT: so many ships may get in, each counts once. `scripts\goal_when.lua` keeps the moments (`is_due(key)`), `scripts\objectives.lua` counts and shows the shortest running TIME LIMIT at the top of the screen.

**A card on its own** (2026-12-24): `rows=,...,battle=cue` with a WHEN and `clips`: no ships, at its moment it plays its clips, each time with a repeating TIMER, never during a cutscene.

**ENDLESS** (2026-12-24): `,endless=1` on a battle card's `target` (`w.endless`): one dies, one replaces it, of the same type (`wave.lua` `refill`, numbers at its top: `AGAIN_AFTER` 4 s, `TOGETHER`, `HIDE_FOR`, `LOST`), never more than the stack holds. With `how=flyby` see FLY BY below. With `when=enter` only while the player is in its box; `again` is never set with it. HOW and `path` as without it. `wave.is_destroyed(name)`: once as many were shot down as the stack holds.

**TURN AROUND** (2026-12-24, not run): `,turn=1` on a red battle card's `target` (`w.turn`; `waves.canTurn(w)`: not green, not `how=fly` / `flyby`, decode drops it there). `scripts\turn_around.lua`, numbers at its top: a group that is after the player (`fly.chasers()` of `battle_groups.lua`), all its ships more than 60 behind their nose and none in the view of `camera.get()`, is put 750 to 850 ahead, just outside the view's edge, with the player's speed, heading their way or up to 90 degrees outward. The whole group at once: only its first ship steers at the player, the others keep their places behind it. At most 3 ships in 3 seconds in the whole level (a bigger group goes alone); one ship on its own may stay on their tail; not with something solid between, in a cutscene, the fly-in or while the player is down. Handles, health, goals and counts stay. With `endless=1` and `how=hunt` (no `path`) the replacements come from such a place too; after `HIDE_FOR` without one, as without it.

**FLY BY and RANDOM SHOTS** (2026-12-24, built, not run): `,how=flyby`: each row of the card is a run of [core.flyby](#ambient-flybys-coreflyby) named `battle_<zone>_<row>`, with an AMBIENT FLYBYS zone's standard settings; without `endless` it makes the row's GROUPS once. A row of craft 0 (mixed): one of three types a group. `path`, `tid` and `spot` mean nothing to it. `when=enter`: groups come only while the player is in the box. `,shots=1` (`w.shots`; only kept with `how=fly` or `flyby`, `waves.isPassive(w)`): short bursts straight ahead now and then (`flyby.bursts`); without it those ships never shoot. `wave.is_destroyed(name)`: once as many were shot down as the stack holds.

**THEN** (2026-12-24): `,then=<s>` on a battle card's `target` (`w.next`, nil: none; the one behind it is `w.next.next`; never with `how=flyby`): once, that long after its ships came, they get other orders in flight. Each only when set, the rest stays: `,thenhow=fly|range|hunt`, `,thenshots=1`, `,thentid=<placed id>` or `,thenspot=x:y:z`. `,thenevent=1`: when `,thenunit=<placed id>` (`,thenhit=1`: is hit), `,thencard=<zone>` or `,thengoal=<key>` (or `,thenons=...`, as `ons`) happens instead, `,thendelay=<s>` later; with `,thentimed=1` the time counts as well: the first of them, with `,thenall=1` all. `waves.changes(w)`: does it change anything? One moment for the whole stack; each set of a repeating TIMER has its own. An enemy it names is attacked however far, also from a `path`; a friend or a place takes them off it. `wave.advance` (from `battle_when.lua`, ten times a second), `battle_groups.order(h, {...})`; `core.flyby` `unsilence(h)` undoes `silence`.

**Several THENs** (2026-12-24, not seen in play): up to `waves.MAX_THENS` (4), one after the other: the second is `,then2=<s>`, `,then2how=` ..., the third `,then3=` ... Each one's seconds count from the one before it. `waves.thens(w)`: the list, `waves.setThens(w, list)` puts it back. `,thendone=1`: not the seconds count, it goes off when what the ships attack or defend until then is destroyed (`waves.targetBefore(w, i)`; `waves.howBefore(w, i)`: the HOW they have until THEN i). `,thenpath=<path>,thennode=<point>`: they leave what they do and fly that path from that point on. `wave.advance(name, w, dt, happened)`: `happened` is `battle_events`: `event(n)`, is that THEN's EVENT true, and `isGone(id)`, is that object destroyed.

**A path's point in an EVENT** (2026-12-24, not seen in play): a line `p:<path>:k<point>` in `ons` / `thenons` (with `n<k>` behind it: k ships): true when a ship that rides the path gets to that point; an open path's last point: to its end. Placed units, flight groups, trains and battle card ships count, each once. `waves.pathRefs(w)`: everything in a card that names a point (`path`, `node`); `waves.dropRef(w, ref)` takes one away. In play `path_watch.lua` counts: `want(path, n)`, `look()`, `count(path, n)`.

**Numbers on IN RANGE, HUNT and ENTER** (2026-12-24, not run in the game): on a battle card's `target`, written only when they are not the usual ones, so older cards read and act as before. `,reach=<units>` with `how=range` (`w.reach`; nil: `waves.REACH` 1500; the card's wheel sets 500 to 10000): how near an enemy must come; they let go of it at `waves.giveUp(reach)` (5/3 of it: 2500), and on a path the enemy must be within 4/3 of it (2000) of the path. `,most=<n>` with `how=hunt` (`w.most`; nil: all): how many groups of the stack go in at once; the others circle or fly their path until one of those is shot down. A group that goes keeps its turn until then. With ENDLESS it counts ships left against a whole group. Counted for each stack, not for the level. `waves.mostUp(w)`: how many groups the stack has. A THEN has its own: `,thenreach=`, `,thenmost=`. `,again=1` with `when=enter` alone (not with ENDLESS or more WHEN cards, not on a placed unit): they come again when all of its ships are gone, the player has been outside and flies in once more; a card on its own plays again on each new visit, at the earliest 10 s after the last time (`CUE_REST` in `battle_when.lua`). A cutscene or a crash is no leaving. `battle_groups.take(h, t)` and `.order(h, t)` take `reach` and `most`; `take` also `stack` (whose groups are counted together) and `full` (ships in a whole group, with ENDLESS).

**A zone's path** (2026-12-23; Lua only): right-click a WAVE or ENDLESS TIES zone (its edge, or anywhere in its box with no object there) > **SPAWN PATH**, or the row in TRIGGERS: a new path from the zone's middle, kept in the zone's `target` as `,path=<name>` (`,ride=<speed>` = RIDE SPEED). What the zone sends appears at the path's first point, rides it, then follows its orders; a wave's groups go one after another, 250 apart. The first point moves with the zone; a renamed path is followed, a deleted one let go. PATH: FROM THE LIST picks one that is there, LET GO OF PATH drops it. `waves.decode` / `spawner.decode` give `path` and `ride` / `ride_speed`.

More WAVE settings (2026-12-23), written only when set: SPACING `,gap=<n>` (between a group's fighters, 40), THEN THE NEXT ONE `,kin=1` (its target destroyed: the nearest object of the same kind, then the player), COUNTS AS WAVE `,counts=<n>`: every WAVE zone with that number sent and all their groups shot down sets off the mission graph's ON WAVE n DESTROYED (`cutscene.wave_destroyed`; play only).

**Cutscene zones** (2026-12-23; `require("core.cut_zones")`, `leveleditor\_lib\cut_zones.lua`): a zone added in cutscene mode (its TRIGGERS button) belongs to the cutscene being edited: it shows only while that one is edited and works only while it plays. Its WAVE zones are sent by the cutscene itself, SENT AT seconds after it starts (`,at=<s>` in the target); played in the editor, their groups go when it ends. SHOWS IN moves a zone (and its path) between the level and a cutscene. Kept in level.json `"editor_data"` `"cut_zones"`, `zone=<name>;cut=<n>` a line. `of(name)` (number or nil), `set(name, n or nil)`, `rename(from, to)`, `any()`, `running()` (the cutscene playing).

`music` (MUSIC, 2026-12-10): the first time the player flies in, the music changes to the zone's song with `music.set`: the song playing (an intro cutscene's) fades out while it fades in, as Ison Corridor's script does after its intro. Once per mission or play test (a death doesn't replay it). The zone's `target` = `"NAME@fade"` (a `music.name` name and seconds, e.g. `"DOGFIGHT_ACTION@0.5"`). The TRIGGERS panel: SONG (a paged list of every song) and FADE (0-5 s). Unbuilt.

**Respawn points** (2026-12-23, OBJECTS > RESPAWN POINT; respawning confirmed): a placed object that is an editor
marker, a see-through sphere with an arrow flying into it (tail: the side the player comes in from, head: the way they
fly). It is selected, moved, turned, copied, deleted, undone and saved like any placed object and belongs to sequences
like one. Shot down, the player comes back at the closest point of the running sequence (leveleditor\scripts\respawn_points.lua,
`world.get_placed("respawn_point")` + `player.set_respawn`); a sequence with none uses its player start, else the
level's. Points win over old maps' `respawn` zones, which still work but are no longer offered for new zones.
**Editor markers:** any object script entry with a `marker` text makes its placed object one: not drawn by the game, not
in the world while the level plays, always level (R only turns it left and right), drawn as the sphere and arrow in the editor, named by the text `ED_MARKER_<MARKER>`.

The colours: `script` cyan, `out_of_bounds` yellow, `kill` red, `attack` orange, `spawner` pink, `respawn` white. The level editor's TRIGGERS panel
offers those four actions, and leveleditor\scripts\triggers.lua runs them in a
test flight: `out_of_bounds` shows OUT OF BOUNDS: TURN BACK with a 5 second countdown, then `player.destroy()`;
`kill` calls `player.destroy()` at once; `attack` sends the flight group named by `target` (`"GROUP n"`, the FLOCK
list's order) after the player (default_ai.lua lets go of its loop, then the game's own attack order, `ai.attack(h,
"player")`); `respawn` (RESPAWN POINT, white, 2026-12-14) makes the zone's middle the player's comeback spot
(`player.set_respawn`, facing the way they flew in; the last one flown through counts); `script` does
nothing built in; `craft_action` runs a craft's action script (above). (The shuttle zones `land`, `drop_cargo`,
`flyby_drop`, `land_takeoff` and `takeoff` and their SPOT arrows were removed 2026-12-16.) The panel's ADD TARGET places a strafe / attack target (`target_n`, side rebel; MOVE HERE,
FACING, SIDE, DEL); zones and targets share the list. A level's own script:

```lua
events.on("trigger", function(name, what)
    if name == "canyon_exit" and what == "enter" then level.win() end
end)
```

## Challenge maps

Added 2026-12-12 (thread "Make a custom challenge map"), 🟡 untested. A custom level with level.json `"type": "challenge"`
(the level editor's LEVEL > SETTINGS > MAP TYPE). Then a **CHALLENGE** button shows on the editor's
top bar after MISSION: its window holds the challenge's options, kept in
level.json `"editor_data"."challenge"` (SAVE keeps them). `leveleditor\scripts\challenge.lua` runs it whenever the
level is played (from the menus, or the editor's FLY / TEST FLIGHT). Sub-modes: **SURVIVAL** (built); RACE (a course of
checkpoints against the clock) and ENDLESS (an ever growing enemy force) come later.

SURVIVAL ("just trigger zones"):
- **Objectives**: placed objects carrying the object script `objective` (right-click > OBJECTIVE, or ADD SCRIPTS >
  OBJECTIVE). What the player defends.
- **Waves**: trigger zones with ACTION **SURVIVAL WAVE**: a WAVE number and rows. Every zone with wave number n goes
  when wave n starts. A zone whose bottom is near the ground (150) sends walkers: AT-ST / AT-PT, COUNT of them on the
  ground in the box; they walk (`control.walk_to`) to 450 from the nearest objective (nearer while a hill hides it) and
  shoot it (`weapon.fire`), or the player when it comes within 500 and they can hit it, walking on (2026-12-23). Higher up it sends TIE flight groups (`core.spawner`, GROUPS of COUNT): every
  group goes for the nearest objective (the player once none is left). A sky zone's rows can also be capital ships
  (2026-12-17, BUGS-AND-FIXES 2.140), COUNT of them (1-4) side by side: a **STAR DESTROYER** (0x28) at least 1500 over
  the ground, facing the nearest objective; its guns and ion cannons get the game's attack order on the player, then the
  objective (`ai.attack`, every 4 s); it is down (and counts as one enemy) once its bridge (500 health) is shot off:
  `core.actions` `blow_up` with `dive`. An **IMPERIAL TANKER** (0x6A, health 400) flies straight at the nearest
  objective (a script path, `path.attach`, 90 a second) and blows up on reaching it: the objective takes 35 % of its
  full health (`world.damage`) plus a blast (`fx.blast`); shot down first, it is a kill. 20 waves at most (`C.MAX_WAVE`). In the editor the play bar's
  **WAVES** drop-down lists them (ALL, WAVE 1.., ADD WAVE): a wave picked shows only its zones (`trigger.show_only`)
  and opens its WAVE panel (its zones, ADD SKY, ADD GROUND).
- **Flow**: READY? / BEGIN! (`hud.announce`, the announcer's voice lines), WAVE n / FINAL WAVE, the counter line
  (`hud.counter`: wave, enemies left, objectives standing, lives). Every enemy of the wave down: WAVE COMPLETED!, the
  **bonus** (CHOOSE 1 OF 3: green HEALTH, red AMMO, blue REPAIR (the objectives back to full) cones ahead of the player,
  fly through one and the others go, 20 s; or RANDOM: one; or OFF), the BREAK, the next wave. After the last wave: won.
  Bonus spots (2026-12-17, BUGS-AND-FIXES 2.137): a pickup placed from OBJECTS > PICKUPS in a challenge map is the spot
  of its colour's bonus (green HEALTH, red AMMO, blue REPAIR): hidden in play (`world.pickup` `on = false`) until a bonus
  offers its kind, then shown where it stands (one use); several of one colour: one at random each bonus; a kind with
  none placed comes ahead of the player. The CHALLENGE panel lists each kind under BONUS (AHEAD / PLACED; a click looks
  at it).
  **POWER-UP (PURPLE)** (2026-12-23, 2.249): a fourth cone, only where the map maker places one (OBJECTS > PICKUPS, challenge
  maps; object script `power_up`, `chance` 5-100 %, default 50, in its SCRIPTS panel). After each cleared wave one of the placed
  ones may show, by its chance, until it is taken or WAVE n INCOMING; it comes on top of the bonus and doesn't use it up. It
  gives one random power-up for the whole next wave: 2X DAMAGE, 2X FIRE RATE, 2X SPEED, SLOW ENEMIES (half speed), OBJECTIVE
  SHIELD (a solid Rogue Squadron 1 dome over one objective still standing, which takes no damage; not rolled with none left).
  The challenge box shows it. Gone at the wave's end, a death, a ship swap, a skip, the run's end and STOP. The list is
  `leveleditor\scripts\power_ups.lua` (`M.LIST`: a new one is one row: `cheats`, `enemies` or `objective`).
- **Lost**: every objective down, or LIVES deaths (0 = unlimited; a custom level's death costs no
  game life, so the challenge counts them). Won or lost, the award screen (`level.win` / `level.lose`: waves survived,
  enemies destroyed, then each only when the map uses it: objectives left, lives left (with LIVES), friendlies left
  (wingmen alive / every wingman the run had), pickups used (bonus cones taken / offered); then the time and the best
  on one line; 2026-12-16). In an editor test flight a toast shows and the test stops.
- **Pause screen** (2026-12-16): the run's goals are its objectives (`level.set_objective`): "Survive N waves (wave n)",
  "Protect the objectives (n of N standing)" when it has objectives, "Don't run out of lives (n left)" with LIVES; each
  turns done (green tick) once met, all of them with a win. The abort row reads END CHALLENGE
  and its page END CHALLENGE? (`pause.set_text`). Both cleared when the run stops. YES ends the run
  (`pause_quit`): CHALLENGE ENDED, then the results screen with the best score saved, as a loss does.
- **Wave events** (2026-12-18, unbuilt): each wave's start and end goes through `cutscene.challenge_wave`, so the
  MISSION graph's **ON CHALLENGE WAVE n START / END** timelines run their events (an ACTION, WAKE a parked ship, CALL a
  hidden group in, a VOICE line...) and any script can react:
  ```lua
  events.on("challenge_wave_start", function(n, index, total, how)
      if how == "final" then hud.announce("THE FLEET IS HERE") end
  end)
  events.on("challenge_wave_end", function(n, index, total, how)
      log("wave " .. n .. " " .. how)   -- "cleared" or "skipped"
  end)
  ```
- The best result per level (waves, then time) is kept in the scripts mod's storage (`challenge_best_<level id>`).

`require("core.challenge")` (`leveleditor\_lib\challenge.lua`): what the editor and the runner share.

| Call | What it does |
|---|---|
| `C.options()` / `C.save(o)` | The running level's options `{ mode, lives, break, bonus, voice, waves }` (`waves`: how many the editor lists) (defaults filled in) / writes them (`level.set_editor_data`, where the level editor is built in) |
| `C.decode(text)` / `C.encode(o)` | The options text: `"mode=survival,lives=0,break=8,bonus=choose,voice=1,waves=0"` |
| `C.decodeWave(text)` / `C.encodeWave(w)` | A SURVIVAL WAVE zone's target: `"wave=1,rows=35:3:2/156:2:1"` (CRAFT:COUNT:GROUPS) <-> `{ wave, rows = { {craft, count, groups}, ... } }` |
| `C.waves()` | The SURVIVAL WAVE zones by wave number `{ [n] = { zone, ... } }`, and the highest number |
| `C.isGround(zone)` / `C.count(zone)` | Ground zone (walkers) or sky (TIEs, capital ships) / the fighters, walkers and capital ships it sends (3 values) |
| `C.isChallenge([cur])` | The running level is a challenge map |
| `C.bonusSpots()` | The pickups placed in the editor (`world.spawned()` of mod `level_editor`, as SAVE keeps them), by bonus kind: `{ health = { {handle, id, x, y, z}, ... }, ammo = ..., repair = ... }` (by placed id; a kind with none: `{}`). 2026-12-17 |
| `C.WALKERS`, `C.CAPITALS` (rows of single ships: 0x28, 0x6A), `C.STAR_DESTROYER`, `C.TANKER`, `C.MAX_SHIPS` (4), `C.SKY_CRAFTS`, `C.GROUND_CRAFTS`, `C.MODES`, `C.BONUS`, `C.POWER_UP` (`"power_up"`), `C.powerSpots()` (the placed POWER-UP cones: `{handle, id, x, y, z, chance}`), `C.paintPower(h)` (purple), `C.BONUS_KINDS` (`{kind, pickup colour, label}`: health green, ammo red, repair blue), `C.DEFAULTS` | Lists |

Logs: tag `challenge:` in lua.log. The numbers (walker ranges, fire rate, bonus time, cone spacing) are at the top of
`leveleditor\scripts\challenge.lua` (Ctrl+R).

## Endless spawners (core.spawner)

`leveleditor\_lib\spawner.lua` (2026-12-09, thread "RS TIE spawns"; unbuilt, untested). Rebel Strike's "endless" TIEs
(API\research\rebel-strike-spawns\RS-TIE-SPAWNS.md): in the cloaking device mission a group of 3 TIEs comes every 2 s
while fewer than 4 groups are up, each is ordered at the player the moment it exists, and a group more than 6000 from
the player is removed, so they pop in and out as needed. A spawner here does the same with the game's own fighters and
AI: each group is a flight group (`world.spawn{class = 0x87, flock = ...}`) given the game's attack order
(`ai.attack`). A library, one copy per mod: a spawner belongs to the mod that made it. Any mission; everything ends
with the mission, a custom level's STOP and Ctrl+R (the ships this mod's spawners made go).

```lua
local spawner = require("core.spawner")
spawner.create { name = "chasers", craft = 0x23, group = 3, every = 2, max_groups = 4,
                 place = "around_player", distance = 3000, despawn = 6000, zone = "canyon_1" }
```

| Call | What it does |
|---|---|
| `spawner.create(t)` | A spawner (settings below); it runs at once unless `active = false`. Its name, or `nil, why` |
| `spawner.set(name, t)` | Changes settings while it runs. `true`, or `false, why` |
| `spawner.start(name)` / `spawner.stop(name [, remove_ships])` | On / off (off: no new groups; `remove_ships`: the groups up go too) |
| `spawner.remove(name [, remove_ships])` | It goes (its ships stay and keep fighting unless `remove_ships`) |
| `spawner.clear()` | Every spawner of this mod goes, with its ships |
| `spawner.info(name)` | `{ name, active, inside, groups, pending, alive, made, killed, culled, next_in, total, max_groups, craft, group, every, zone, place, despawn, target, ordered }` or `nil`. `killed`: fighters shot down; `culled`: groups removed for being too far; `ordered`: `"ai.attack"`, or `"follow"` on an engine before `ai.attack` (the group's leader is put on the target twice a second instead) |
| `spawner.list()` | `{ info, ... }` of this mod's spawners |
| `spawner.groups(name)` | The handles of its groups now (flight groups: `world.flock`) |

| Setting | Default | What it is |
|---|---|---|
| `name` | `spawner_1`, ... | Unique in the mod |
| `craft` | `0x23` | The fighters' class (a flight group craft: 0x23 TIE fighter, 0x25 interceptor, 0x26 bomber, 0x27 advanced, 0x6C..0x71 rebels, ...) |
| `group`, `formation`, `spacing` | 3, 0, 40 | Fighters a group (1-12), formation (0 V .. 7 wedge), spacing |
| `every` | 2 | Seconds between groups |
| `max_groups` / `max_alive` | 4 / none | Groups / fighters up at once: the next one comes when one is shot down or removed |
| `total` | none (endless) | Groups it makes in all; then `on_empty` once the last is gone |
| `zone` | none | A trigger zone's name: it only makes groups while the player is inside (none: everywhere) |
| `place` | `"around_player"` | `"around_player"`: `distance` (3000) away, in the arc `angle` ({110, 250} degrees off the player's nose: behind and beside, where it can't be seen appearing), `height` ({-150, 400}) off the player's. `"point"`: at `at = {x, y, z}`, up to `scatter` round it. A group faces the player |
| `target` | `"player"` | What groups go after. A handle (a transport, Raid on Bakura): at most `target_groups` (2) groups go for it, the rest for the player, and all go back to the player when it is gone |
| `target_classes` | none | Instead of a handle: a list of classes (`{ 0x67 }`, rebel transports). Each new group goes for the nearest live object of one of them that `world.spawn` made, with the same `target_groups` limit; a group whose ship is destroyed goes for the next one, none left: the player |
| `despawn` | 6000 | A group whose fighters are all further than this from the player is removed (0: never) |
| `speed` | 0 | Cruise speed (0: the craft's own) |
| `path`, `ride_speed` | none, 0 | (2026-12-23) A spline path's name (2 points or more): each group appears at its first point, rides it, then gets its order (`ai.attack` given earlier takes it off the path). `ride_speed`: how fast (0: `spawner.RIDE_SPEED`, 165; the whole group speeds up with `world.set_speed_scale`). A LOOP path: it circles there for good |
| `delay` | 0 | Seconds before the first group (2026-12-23) |
| `then_classes` | none | (2026-12-23) With a handle as `target`: when it is gone, its groups go for the nearest live object of one of these classes to where it was, and so on; none left: the player |
| `on_arrive(h, info)` | | (2026-12-23) A group got its order: at once, or with `path` when it has ridden it |
| `on_spawn(h, info)`, `on_kill(info, n)`, `on_empty(info)` | | A group made; `n` fighters shot down; `total` reached and the last group gone |

It looks every 0.25 s (Bakura's director's ping). Spawns wait while the player has no craft, except while a cutscene plays (a spawner with a `path` or `place = "point"` and no `zone` goes on). After a death the groups
after the player are given the new craft. A spawned group carries the object script entry `{ name = "spawner" }`
(`world.set_scripts`), so a custom level's default AI (leveleditor\scripts\default_ai.lua) leaves it alone.
`target = "none"` (2026-12-10): no attack order at all; the game's AI flies the groups and a mod moves them (the WAVE zones' GO TO).

`spawner.decode(text)` / `spawner.encode(t)`: the ENDLESS TIES zone's settings text; decode gives `spawner.create`'s names
(`total`, false = endless; `chase` with `target_classes`, the kind's classes (`spawner.CHASE_KINDS`); `place = "point"` with
`at = {x, y, z}`). `spawner.ZONE_DEFAULTS`: the zone's defaults (off settings are `false`, so `spawner.set` clears them). Test mod: `tie_spawner_test`
(Left Ctrl + Left Shift + M: Fondor's chasers round you, with a count on the HUD).

## Ambient flybys (core.flyby)

`leveleditor\_lib\flyby.lua` (2026-12-17, the level editor's AMBIENT FLYBYS zone). While the player is in a zone, flight
groups (`world.spawn{class = 0x87, flock = ...}`, `act = true`) appear near them: a pass point 450-950 ahead and to a
side, reached head on (from 3200 ahead, across the player's path) or overtaking (from 1700 behind), the leader flown by
`ai.control` / `ai.steer_to` and its fighters following in formation, random bursts (`weapon.auto`, 0.4-1 s) while
passing; past the point they climb 700-1600 or peel off to the side, and a group is removed once none of its fighters is
in the camera's sight (within 70? of its heading and 7000) or within 1200 of the player (any group after 45 s, out of
sight). SIDE `"enemy"`: the other side's craft (TIEs for a Rebel player, Rebel craft for an Imperial one,
`player.get_team`); `"allied"`: the player's own. A library, one copy per mod; it ends with the mission, a custom level's
STOP and Ctrl+R (this mod's flyby ships go).

| Call | What it does |
|---|---|
| `flyby.start(name, t)` | Makes it (or changes its settings) and starts it. `t`: `zone` (a trigger zone: groups come only while the player is inside; nil everywhere), `side` (`"enemy"` / `"allied"`), `kind` (0 MIXED, 1 FIGHTER: X-wing / TIE fighter, 2 INTERCEPTOR: A-wing / TIE interceptor, 3 BOMBER: Y-wing / TIE bomber), `group` (fighters, 1-12, default 3; a zone's text: 6 at most), `every` (seconds between groups, default 8, x 0.75-1.25), `max_groups` (up at once, 1-4, default 2), `fire` (default true). Also (2026-12-24, built, not run): `zone` as a box `{x, y, z, sx, sy, sz}`, `craft` (a class, instead of `kind`), `team` (`"rebel"` / `"imperial"`, instead of `side`), `total` (groups in all; none: endless), `silent` (without `fire` no shot at all, their own AI's neither), `around = "camera"` (it passes the camera, not the player). Its name |
| `flyby.stop(name [, remove_ships])` | No new groups (`remove_ships`: the ones up go now). `true`, or `false, why` |
| `flyby.remove(name)` | It goes, with its ships |
| `flyby.bursts(h, g)` | A passing group's random bursts for any group: call it every `flyby.TICK` (0.2) seconds with a table `g` of your own for that group (`g.silenced = true` when it was silenced) |
| `flyby.silence(h [, bursts])` | The group's own AI doesn't shoot; `bursts`: with ammo for `flyby.bursts`. Give it again now and then: its fighters come in over some frames |
| `flyby.info(name)` | `{ name, active, inside, groups, pending, made, killed, total, side, kind, group, every, max_groups, fire, zone }` or `nil` |
| `flyby.clear()` | Every flyby of this mod goes, with its ships |
| `flyby.decode(text)` / `flyby.encode(t)` | A zone's target text, `"side=enemy,kind=0,group=3,every=8,max=2,fire=1"` |
| `flyby.KINDS` / `flyby.ZONE_DEFAULTS` | `{ { 0, "MIXED" }, ... }` / the settings a new zone gets |

## Action scripts (core.actions)

(2026-12-15, pure Lua, untested as a library; the blow-up and ion shock were confirmed 2026-12-14 as the sd_actions
mod.) `local actions = require("core.actions")` (`leveleditor\_lib\actions.lua`): ready-made actions for cutscenes,
trigger zones, mission scripts and mods. Each run follows its object as it moves, runs on its own `update` loop and
ends at mission end. Uses only the mod API (`world.*`, `fx.*`, `ai.attack`, `weapon.fire`). Effect files it uses:
`sd_hull_blast`, `sd_core_blast`, `sd_ion_sparks` (shipped in `mods\action_test\objects\effects\` for now, a developer mod: without it
those blasts are missing; read at level load), and the engine's `blast`, `damage_pop`, `fire_smoke`, `smoke_plume`, `sd_fire`. Test mod:
`mods\action_test` (developer), Keypad 1-9 and 0.

| Call | What it does |
|---|---|
| `actions.run(name, h [, opts])` | Starts action `name` on object `h` (a handle; `nil` for a point action; ignored by a `world` action). `opts`: any of its options (missing ones: its defaults). Returns a run id, or `nil, why`. |
| `actions.settle(name, h [, opts])` | (2026-12-18) The action's lasting end on object `h` at once, with no effects: what a skipped cutscene leaves. `blow_up` / `dive_on_fire`: the ship and its parts removed; `destroy` / `destroy_<part>`: that part destroyed quietly; `superlaser`: its `then_action`'s end; the others leave nothing that lasts. Runs on `h` going now end first. `true`, or `false, why`. |
| `actions.stop(id)` | Ends a run early (`true`, or `false`: no such run). |
| `actions.stop_all()` | Ends every run. |
| `actions.running([h])` | `{ {id, name, handle, age}, ... }`, only `h`'s with a handle. |
| `actions.list()` | `{ {name, label, options = {defaults}, point, target, world}, ... }` for menus (`target`: it takes a second object, `opts.target`; `world`: the whole level, no object; `cutscene.set_actions` takes this list). |

| Action | What happens | Options (default) |
|---|---|---|
| `blow_up` | Its guns go quiet; explosions run from the nose along the hull to the middle, growing, fires start where they pass; the middle bursts; then the big blast from the middle and the ship and its parts are removed (as the Mon Cal cruiser in the Death Star scene). `dive = true`: after the burst it dives down burning and blows on the ground | `size` 1, `run_time` 3, `middle_time` 1, `final_delay` 1, `fires` true, `dive` false, `pitch` 25, `roll` 15, `gravity` 40, `space_time` 12 |
| `play_effect` | (2026-12-23) One effect file (`objects\effects\`, the level's own too) at a spot of the object, riding along with it: a hit on a hull in a cutscene | `effect` "blast", `scale` 1, `at` "0 0 0" (right, up, nose from its origin; text or a table), `hull` false (true: moved onto the drawn hull) |
| `ion_shock` | Blue sparks over the hull; every part (guns, ion cannons, bridge, shield bubbles; else the object) takes a real ion hit every 0.5 s (the game's sparks) and is stunned for the rest. Stopped early: they recover at once | `time` 8, `rate` 14 (sparks a second), `size` 1 |
| `dive_on_fire` | Fires on the hull, nose drops, it rolls and sinks faster, pops on the hull, the big blast on the ground (space: drifts and tumbles, then blows) | `size` 1, `pitch` 25, `roll` 15, `gravity` 40, `space_time` 12, `fires` 3 |
| `rock` | A jolt (as from a blast nearby) that swings and settles back while it keeps moving | `strength` 1, `time` 2.5 |
| `barrage` | Laser bolts (`fx.bolt`) rain down, each hit a blast that hurts what is there. Onto `at` (a point), else onto `target` (an object, followed) from the object (a Star Destroyer bombarding), else onto the object; from `from`, else from the object (with a target), else from 4000 above the spot. No object needed with `from` + `at` | `from` {x,y,z}, `at`, `count` 12, `every` 0.25, `radius` 600, `colour` "#3cff4c", `width` 2, `damage` 300, `blast_radius` 200, `size` 1, `ground` true, `hurt_player` true |
| `superlaser` | The Death Star's shot (`fx.superlaser`) at the object; `then_action` runs on it when the beam arrives. Other fields go to `fx.superlaser` as they are (`from`, `sky`, `time`, `width`, ...); no `from` / `sky`: 8000 above the camera | `then_action` "blow_up" ("none": nothing), `then_options` |
| `target_fire` | Targeted fire: every gun of the object (its own and its parts' guns and ion cannons; not the bridge or shield bubbles) gets the game's attack order on `target` only (`ai.attack`, renewed every 2 s) and, with `force`, opens fire on a timer (`weapon.fire`, at any range). Ends when `time` runs out, or it or the target is gone; then the guns get `after` | `target` (a handle or "player", needed), `time` 0 (until stopped), `rate` 2 (shots a second per gun), `force` true, `after` "player" (`false`: leave them) |
| `weather` | (2026-12-17, `world`: no object) The weather changes to a preset of `core.weather` (below), fading over `fade` s | `type` "rain" ("snow", "none"), `amount` "heavy" ("none", "light", "medium"), `fade` 3 |
| `weather_none`, `weather_rain_light`, `weather_rain_medium`, `weather_rain_heavy`, `weather_snow_light`, `weather_snow_medium`, `weather_snow_heavy` | (2026-12-17, `world`) One preset each, for the graphs' ACTION list ("Weather: snow, heavy") and ADD EVENT's WEATHER rows | `fade` 3 |
| `destroy`, `destroy_shields`, `destroy_bridge`, `destroy_ions`, `destroy_guns` | (2026-12-17, `core.destroy`) The object, or a part of it, is destroyed the game's own way after `delay` s (`effects = false`: removed quietly, no blast). `destroy_*`: one part each, for the graphs' ACTION list ("Destroy: its shield generators (a Star Destroyer's tower domes)"). While the level editor is editing (a cutscene previewed in edit mode) nothing is destroyed, only logged | `part` "whole" (`destroy` only: "shields", "shield_left", "shield_right", "belly", "bridge", "ions", "guns", "parts", or a `world.parts` number), `delay` 0, `effects` true |
| `destroy_objects` | (2026-12-17, `world`: no object) The placed objects `targets` names are destroyed, or parts of them (`core.destroy`): what the DESTROY OBJECTS zones and ADD EVENT's DESTROY OBJECTS use | `targets` "" (placed ids with an optional part: "12/15:shields/15:3"), `delay` 0, `effects` true |

**core.weather** (2026-12-17, `leveleditor\_lib\weather.lua`, pure Lua over `env.set_weather`): the weather presets the level editor uses everywhere (the WEATHER zones, the weather ACTIONs, ADD EVENT's WEATHER, WORLD > WEATHER's PRESETS). `local weather = require("core.weather")`. `weather.set(type, amount [, fade])`: `type` `"rain"`, `"snow"` or `"none"`, `amount` `"none"` (0: what falls fades out, then stops), `"light"` (0.3, wind 10), `"medium"` (0.6, wind 50) or `"heavy"` (1, wind 140; snow at 1 is a blizzard, the view closes in), the wind along x and 0.3 of it along z; NONE keeps the wind; `true`, or `false` and why. `weather.encode(type, amount, fade)` -> `"rain@heavy@3"`, `weather.decode(text)` -> type, amount, fade (unknown parts: rain, heavy, 3). `weather.TYPES`, `weather.AMOUNTS` (`{id, label, amount, wind, info}`), `weather.amount(id)`, `weather.FADE` (3). In the level editor a change made by it is only for the test: the level's own weather comes back on `level_stop` (TEST FLIGHT / REAL PLAY stopped), or when a cutscene previewed in edit mode ends.

**core.destroy** (2026-12-17, `leveleditor\_lib\destroy.lua`, pure Lua over `world.destroy`, `world.damage`, `world.remove`, `world.parts`, `world.spawned`): destroys placed objects, or parts of them, from a script event (the DESTROY OBJECTS zones, the destroy ACTIONs, ADD EVENT's DESTROY OBJECTS). `local destroy = require("core.destroy")`. Targets are placed-object ids (`world.spawned` `id`: saved with the level, the same after a load or a Play / Stop; a pasted copy has its own id), each with an optional part after `:`: `destroy.PARTS` ids `whole`, `shields` (a Star Destroyer's two tower shield domes, OBJsdShieldGen 0x2A above its hull), `shield_left`, `shield_right`, `belly` (the dome under the hull), `bridge` (0x2B), `ions` (0x2C), `guns` (0x2E), `parts` (all), or a `world.parts` number. `destroy.run(targets [, {delay, effects}])` (text "12/15:shields" or a list `{ {id, part}, ... }`; `true`, or `false` and why; missing ones are logged), `destroy.run_object(h, part [, effects])` (one handle; the number destroyed, or `nil` and why), `destroy.parse(text)` / `destroy.format(list)`, `destroy.encode(list, delay, effects)` -> `"12/15:shields@2@1"` (a DESTROY OBJECTS zone's target) / `destroy.decode(text)` -> list, delay, effects, `destroy.placed(id)`, `destroy.name(id)` ("STAR DESTROYER #12"), `destroy.label(entry)`, `destroy.part_label(part)`, `destroy.parts_of(h, part)` (the live part handles), `destroy.has_part(h, part)`. **The game's own way:** a whole object gets `world.destroy` (its explosion, wreck, death script, ON DEATH); one no hit can kill (hit points 999999: a Star Destroyer) gets `blow_up`; a part takes a hit too big to live through (`world.damage`), so its own Damage and death run: a shield dome bangs, swaps to its burnt husk and burns inside (OBJsdShieldGen::Killed? 7FD0A320). The ship itself doesn't react; the mission does through ON DEATH / the mission graph. `effects = false`: `world.remove` (no blast, no wreck, no death events). While the level editor is editing (nothing playing) it only logs: SAVE would lose the objects otherwise.

## Laser bolt ends

Every laser bolt, yours and the AI's, ends one of two ways (`LaserBoltUpdate` 7FC6E120, hooked by `bolt_end.cpp`):
- **range**: it flew its range (2 x its speed: 1200 for the X-wing), faded from 95% and vanished where its head was.
  The game shows nothing there.
- **hit**: it hit something (ground, water, an object). The game plays its own hit effect (sparks, splash,
  scorch, the target's damage effect), and the streak shrinks into the hit point.

Each end is handled the next frame (game thread): the shooter's `LaserEnd` stats pick an effect, then mods get
`"bolt_end"`. Added 2026-12-03 (thread "Add mini explosions where laser bolts end").

**The `LaserEnd` stats** (object files, see [Object stats](#object-stats)): on the 15 `playercraft_*` files, the
26 `weapons\ai_laser_*` files, and the AI class files that fire a known laser (`"weapon"`: use that laser's file).

| Field | Values | Default |
|---|---|---|
| `LaserEnd` | `"none"`, `"puff"` (the game's small fireball, the probe droid's death pop), `"spark"` (the laser hit spark burst), `"both"`; on an AI class `"weapon"` | `"none"` (`"weapon"` on AI classes) |
| `LaserEndScale` | size multiplier, above 0 (up to 20) | `1.0` |
| `LaserEndOnHit` | also play it where bolts hit; an effect file then sits on the drawn hull of the object it struck and moves with it (2026-12-23; as `fx.effect` `attach` + `on_hull`). `puff` / `spark` / `both` stay in the world, and so does a hit on a class that never calls HitSound (your own craft) | `false` |
| `LaserEndSound` | the fireball's bang (sound 0x92) | `false` |
| `LaserEndChance` | share of bolt ends that play it, picked at random per bolt: `1` every bolt, `0.5` about half (0..1; added 2026-12-05, unbuilt) | `1.0` |

The game's own files say `"none"`, so nothing changes until a file, a mod or `stats.set` says otherwise. At most 24
effects start a frame (bolt ends and `fx.effect` together), so a big fight doesn't flood the game's effect pools.

```lua
stats.set("playercraft_xwing", { LaserEnd = "puff", LaserEndScale = 1.5 })
stats.set("aicraft_tie_fighter", "LaserEnd", "spark")    -- TIEs only (their own value beats their laser file's)
```

### events.on("bolt_end", function(e))

| Field of `e` | |
|---|---|
| `x`, `y`, `z` | where it ended (the hit point for a hit) |
| `dx`, `dy`, `dz` | the bolt's direction (unit) |
| `how` | `"range"` or `"hit"` |
| `owner` | the shooter's handle; `object` its object (0 when it is gone) |
| `player` | your bolt |
| `ion` | an ion bolt |

Every bolt ending raises it, whatever its `LaserEnd` (a light for the lighting engine, a counter, your own effect).
In a big fight that can be dozens a frame: keep the handler short.

```lua
events.on("bolt_end", function(e)
    if e.player and e.how == "range" then fx.effect("spark", e.x, e.y, e.z, { scale = 0.5 }) end
end)
```

### fx.effect(name, x, y, z [, options])

Plays one of the game's effects at a point, next frame. `name`: `"puff"`, `"spark"` or `"both"`, or (added 2026-12-06,
unbuilt) the name of an effect file, `objects\effects\<name>.json` (layers of the game's puffs, fireballs, clusters,
sparks, impact blasts, flak smoke and sounds, plus (E2a) drawn sprites, rings, streaks and coloured light flashes and (E2b) screen warps; see OBJECT-JSON.md section 16 "E1", "E2a" and "E2b"; mods and custom levels can add their own in
their `objects\effects\`; an effect's sound layer can play a custom WAV from `objects\sounds\`, see OBJECT-JSON.md "Custom
sounds"). Options: `scale` (size, default 1), `time` (effect files: 2 = twice as slow), `sound` (the
fireball's bang, default false; effect files say their own), `dx`, `dy`, `dz` (the direction the sparks fly back from;
default straight down, so they go up). `colour` (`"#rrggbb"` or 0xRRGGBB: fills an effect file's `"bolt"` colours), `attach` (2026-12-23: a game handle, as the events give; an effect file's drawn layers and its puffs, fireballs and clusters then move and turn with that object, except layers with `"Ride": false`; `x, y, z` stay a world spot), `on_hull` (2026-12-23, needs `attach`: `true` moves the spot to the nearest point of the object as it is drawn, within 100 units; the shape that shots strike can stand 15 to 40 units off the hull you see, as at a cruiser's bow. It waits for the object's next draw, at most 0.1 s; not drawn by then or nothing that near: played at `x, y, z`). Returns `true`, or `nil` and why. The `"debris"` layer type (2026-12-09, unbuilt) throws the game's own hit debris pieces back from `dx`, `dy`, `dz` (give the way into the hull, they fly out of it); the default file `damage_debris` adds sparks and a small fireball, `damage_pop` is a small hull pop and `damage_fire` a small fire + smoke for `fx.emitter` (the `rs_damage_fire` mod's).

```lua
fx.effect("fighter_explosion", x, y, z, { scale = 2 })
```

### fx.emitter(name, options): the game's own fire and smoke

Starts effect file `name`'s `"fire"` and `"smoke_plume"` layers as the **game's own emitters**: the flames of Endor's
burning Star Destroyer (39-frame explosion flipbook sprites) and its black-to-grey smoke columns (fire decode 2026-12-09,
`API\research\fire\GAME-FIRE.md`). They burn until stopped. Riding a ship, the game moves them with it, and they go out when
it is gone. Other layer types in the file are ignored here (play those with `fx.effect`). Added 2026-12-09, unbuilt.

| Option | |
|---|---|
| `x`, `y`, `z` | where it stands (not riding anything) |
| `attach` | a game handle to ride (`world.pick`, `world.info`, a `world.spawn` handle) |
| `node` | ride that model node of it (a turret, the bridge, ...); it sits on the node itself and `offset` is ignored |
| `offset` | `{x, y, z}` (or `{x =, y =, z =}`) from the object's centre, in its own axes (right, up, forward) |
| `scale` | grows the flames' size, speed and spread (default 1, up to 50) |
| `time` | seconds until it goes out by itself (default: until stopped) |
| `fade` | seconds it takes to die down when it goes out (default 1) |

Returns its id, or `nil, why`. At most 64 at once (96 game emitters in all). They start on the next frame while the game runs.

| | |
|---|---|
| `fx.emitter_stop(id [, fade])` | Puts one out, dying down over `fade` s (default 1; 0 = at once). `false`: it is gone already. `fx.emitter_stop()` (no id) puts out all. |
| `fx.emitters()` | `{ {id, name, started, burning, attach, node}, ... }`: `burning` = how many game emitters it still has |

Lua reloading (Ctrl+R) puts every emitter out. Default files: `fire` (the SD bridge kill's), `sd_fire` (Endor's), `big_fire`,
`smoke_plume`, `fire_smoke` (fire + smoke column). Played with `fx.effect` (or from a weapon or LaserEnd) the same files burn
their `Duration` and then die down.

```lua
local h = world.pick()
if h then fx.emitter("fire_smoke", { attach = h, offset = {0, 10, -20}, scale = 2 }) end
```

The `fire_test` mod tries it: Left Ctrl + Left Shift + I sets the ship you aim at on fire, Left Ctrl + Left Shift + O puts
every fire out, Left Ctrl + Left Shift + K plays the effect once above your craft. The `rs_damage_fire` mod (Rebel Strike's
damage effects) uses it too: Left Ctrl + Left Shift + F sets the ship you aim at burning, + G puts every fire out.

### Placed emitters (the level editor's EMITTERS)

(2026-12-09, unbuilt: normal rebuild.) Spots that keep an effect file's fire / smoke_plume layers burning, without a
time limit, saved with a custom level as `"emitters"` in level.json (`level.save`) and put back at the level's start:
`[ { "id": 1, "effect": "fire_smoke", "pos": [x, y, z], "parent": 4, "scale": 1.5, "on": false }, ... ]` (`scale` 1,
`on` true and no `parent` are left out). `parent` is a placed object's id (`world.spawned()` `id`): the emitter rides
that object (made again on FLY / STOP: it follows the new one), and `pos` is then its offset in the object's own axes;
while the object is gone (destroyed, not made yet) its fire dies down and waits. Each keeps one `fx.emitter` alive and starts it again when it goes out (a Lua reload, the game clearing
its particles), so they last through FLY / PLAY SCENE / STOP; a change puts it out and starts it again at once. They
go out when the level ends. 32 at most.

| Function | What it does |
|---|---|
| `placed.add_emitter{effect =, x =, y =, z = [, scale = 1] [, on = true] [, parent = placed id]}` | A new one at that world spot (with `parent`: riding it from there). Its id, or `nil, why` (no such effect file, no fire / smoke_plume layer in it, the parent is not in the level now, 32 already) |
| `placed.set_emitter(id, {effect, x, y, z, scale, on, parent})` | Changes it (fields left out stay). `x, y, z` are always a world spot; `parent = false` (or 0) lets go where it is. `true`, or `false, why` |
| `placed.remove_emitter(id)` | Puts it out at once and forgets it. `false`: no such one |
| `placed.list_emitters()` | `{ {id, effect, x, y, z, scale, on, parent, parent_here, burning}, ... }` (`x, y, z`: where it is now, in the world; `burning`: game emitters alive for it) |
| `placed.get_selected_emitter()` | The editor's selected one (`nil` none) and a count of clicks that picked one (it changes on every pick) |
| `placed.set_selected_emitter(id)` | Selects one (`nil`: none) |
| `placed.show_emitters([on])` | Shows the orange dots and lets them take clicks (the level editor: level edit, not flying). Returns whether they show |
| `fx.emitter_effects()` | The effect file names (objects\effects\) with a fire / smoke_plume layer |

### Trees (the game's own ground trees, custom levels)

Added 2026-12-12 ("yavin trees next"), unbuilt, 🟡 untested. `trees.cpp`. Yavin's trees are not objects: the game draws them with its own ground decoration system (LODs, a random green tint per tree, collision: crafts crash into them). `trees.*` fills that system in a custom level: after every change the game's tree list is built again next frame from our list (API\research\decode-1212\DECODE-1212.md item 58). The models come from their own level on the disc (a donor pack kept until the level ends), Revenge on Yavin's first. Custom levels only; an original mission's trees are never touched. Saved with the level as `"trees"` in level.json: `[ { "model", "x", "y", "z", "yaw" (left out when 0), "ground" (left out when true) }, ... ]`. 8000 at most.

| Call | What it does |
|---|---|
| `trees.add{model, x, z, y, yaw, ground, height, width}` | One tree. `model` defaults to `"gfxyavintree1"` (also `gfxyavintree2`, `gfxyavintree3`; any level's ground-decoration model name works). `ground` (default: true when no `y`) puts it on the heightmap. `height` / `width` (default 1, 0.25 to 1.99) size it; collision stays the model's own, so a craft passes through the top of a tall tree. Returns its index, or `nil` and why |
| `trees.add_many({spec, ...})` | Many at once (one rebuild). Returns how many were added |
| `trees.get_limits()` | `{ trees = 8000, sprites = 150000, tree_count, sprite_count, forest_count }` (`forest_count`: the forest area's trees, which take the room the placed ones leave): the most game trees and sprite trees a level holds and how many it has now (added 2026-12-17, BUGS-AND-FIXES 2.149). `add` / `add_many` skip a tree once its kind is full (`add` says why: `"too many sprite trees (150000)"`); the level editor's TREES brush reads it and says **SPRITE TREE LIMIT REACHED** instead of raising the ground and wall with no trees on it |
| `trees.remove(i)` / `trees.remove_near(x, z, r)` / `trees.clear()` | Take trees out (`remove_near` returns how many went) |
| `trees.list()` / `trees.near(x, z, r)` / `trees.count()` | `{ {index, model, x, y, z, yaw, ground}, ... }` |
| `trees.models()` | The tree models the editor offers: Yavin's three |
| `trees.sprite_models()` | Sprite trees (added 2026-12-15): `{ {name, group, top}, ... }`, every `.glb` model named `sprite_<group>_<n>` (made by `tools\sprite_trees\make_sprite_trees.bat` into `leveleditor\models\`, which is now read as a model folder too; `objects\models\` wins a name). `top`: the card's height in metres. A tree whose `model` is a `.glb` is a **sprite tree**: same list, saved the same, `near` / `remove_near` / the brush treat it the same, but it is drawn by us (`weapon_models.cpp`, all trees of one texture in one draw, cut-out alpha from the glTF `alphaMode` MASK), out to 9000 x **Ground detail distance** (in edit mode at least 40,000, since 2026-12-17). Only the trunk is solid (an upright cylinder, the tree's full height, radius about 2.2% of it: crafts and shots hit it, the leaves are flown through); no LOD, no tint. 150000 sprite trees at most since 2026-12-17 (was 40000; on top of the 8000 game trees; `trees.get_limits()`). Past a third of that distance only half of them are drawn, past two thirds a quarter (the same trees every frame, a little wider to fill the gaps), and over 120,000 vertices a frame the far bands thin out more, so a huge forest never fills the frame's vertex buffer (BUGS-AND-FIXES 2.149); `height` / `width` go to 10 for them; `ground` y is taken when the list changes. The level editor's TREE BRUSH (`trees.set_brush`) offers one button per group (REDWOOD, ENDOR ...). Sprite models are left out of `placed.model_files()` |
| `trees.forest_layer{models, gap, density, height, width, variety, margin, seed}` | **The forest area** (added 2026-12-17, BUGS-AND-FIXES 2.150): cells of 64 units where sprite trees grow by themselves, in **layers**: each layer has its own trees and its own cells, and a cell can be in several (trees with a bush floor under them). Returns the id (from 1) of the layer with just these settings (`seed` left out: any), else makes a new one (32 at most; its seed from its id); `nil, why` for no models or a model that is no sprite tree. Settings: `models` sprite tree models (`trees.sprite_models` names), mixed at random; `gap` (8-1000, default 48): a grid this far apart, each spot moved at random up to 0.4 gap, so two trees of a layer never stand closer than 0.2 gap; `density` (0-1, 0.85): the share of spots that get a tree; `height` / `width` (0.25-10, 1), `variety` (0-0.9, 0: each tree +- this share); `margin` (0-1000, 40): none within this of raised ground (an inner canopy cell, all 8 neighbours in the canopy area, as the editor raises) |
| `trees.forest_paint(x, z, r, id)` / `trees.forest_fill(x0, z0, x1, z1, id)` / `trees.forest_erase(x, z, r[, id])` | Add the cells in the circle / box to layer `id` (fill: 0 if the box is over 400,000 cells), take them out of that layer (no id: every layer); how many changed. Custom levels only (erase works anywhere) |
| `trees.forest_clear([id])` / `trees.in_forest(x, z[, id])` | That layer's cells gone (no id: every layer, and the layers) / whether x, z is in that layer (no id: any) |
| `trees.set_forest(id, {models, gap, ...})` | Changes layer `id`'s settings (any left out: as they are); its trees grow again. `true`, or `false, why` |
| `trees.get_forest()` | `{cells, trees, full, layers = { {id, models, gap, density, height, width, variety, margin, seed, cells, trees}, ... }}`: the cells in any layer, the trees grown in the last build, `full` when it ran out of sprite tree room, and each layer. The trees are not in `trees.list`: they come from the cells and the seed, the same every time, made again after any change (cells, settings, canopy area); they take the sprite tree room the placed ones leave (`trees.get_limits().forest_count`). level.json saves one `"trees"` entry `{forest = true, layers = [{models, gap, density, height, width, variety, margin, seed, cell, area}, ...]}` (`area` as the canopy's runs; empty layers left out; the first form, one layer in the entry itself, still loads) |
| `trees.forest_wall{depth = 6, min_cells = 64}` | Auto-wall: the forest area's cells more than `depth` cells from its edge (a path, its border; 8 neighbours a step) in touching groups of at least `min_cells` go into the canopy area (the canopy on), so no trees grow there. Returns `{ {cells, x0, z0, x1, z1}, ... }`, the groups' boxes in world units, largest first; the caller raises the ground in them (the level editor's AUTO-WALL runs FOREST's raise, texture and canopy) |
| `trees.free(x, z, gap)` | True when no tree stands within `gap` of x, z (a grid: fast enough for a brush asking thousands of times) |
| `trees.rebuild()` / `trees.error()` | Build again next frame / why the last build failed (`""` none) |
| `trees.set_canopy{model, above, height}` / `trees.set_canopy(false)` | Yavin's green canopy: a carpet of tree tops the game lays around the camera (out to about 1000, following it). With a painted area (`canopy_paint`) only there, its top `height` over the ground (0, the default: the trees' own top); without one over all ground higher than `above` (Yavin's own way: default -100000). `model` defaults to `"gfxyavintreetop1"`. Saved in the `"trees"` list as one `{ "model", "canopy": true, "above", "height", "cell", "area" }` entry (area: runs of 64-unit cells). Returns true, or false and why |
| `trees.get_canopy()` | `{model, above, height, cells}` (cells: the painted area's), or nil when off |
| `trees.canopy_paint(x, z, radius)` / `trees.canopy_erase(x, z, radius)` | Adds the circle to the canopy's painted area (64-unit cells; turns the canopy on) / cuts it out. Returns how many cells changed. The level editor's FOREST brush |
| `trees.canopy_clear()` | No painted area (the canopy, if on, goes back over all the ground) |
| `trees.in_canopy(x, z)` | True inside the painted area |
| `trees.canopy_edge(x, z, reach)` | `{{x, z}, ...}`: the middles of the area's edge cells within reach (the editor lines them with trees) |
| `trees.set_size_all{height, width}` | Every tree that size (0.25 to 1.99; sprite trees to 10). Returns how many |
| `trees.pointer_ground()` | `{x, y, z, held}` (`held`: a left press in the world is still down) where the free camera's mouse pointer meets the ground, or nil (camera off, pointing at the sky). Added 2026-12-12 |
| (tree detail) | How far trees keep their full model and how far they draw are the launcher's DISPLAY > GRAPHICS rows **Tree detail distance** and **Ground detail distance** (graphics.json `tree_detail_distance`, default 3x the game's 600; `ground_prop_distance`), for every level. (`trees.set_detail` was replaced by them, 2026-12-12) |


    -- a forest around you (console, one line, in a custom level while flying)
    p = player.position() or {x = 0, z = 0}; for i = 1, 600 do trees.add{ model = trees.models()[math.random(3)], x = p.x + math.random(-1500, 1500), z = p.z + math.random(-1500, 1500), yaw = math.random(0, 359) } end; trees.set_canopy{}

### Placed custom models (the level editor's CUSTOM MODELS)

Added 2026-12-09 ("getting custom models to load into the level editor"), unbuilt. `placed_models.cpp`, drawn by `weapon_models.cpp` (the .glb reader the custom weapon models and the RS1 crafts use).
Your own `.glb` files (glTF binary, textures inside) from `objects\models\` next to red_two.exe, a mod's `objects\models\`, or the custom level's own `objects\models\` (a file replaces one of the same name; Ctrl+R reads the folders again), put down as **scenery**: drawn every frame at their spot, turn and size. Not game objects (not on the radar, they take no damage, for now), but **solid** (2026-12-09, unbuilt, `model_collision.cpp`): crafts crash into them, shots and bombs stop on them, AI can't see through them, and their roofs count as ground (landing, walkers) on levels with a heightmap. A hit on one is a hit on the ground to the game. The collision mesh is the parts under a glTF node (object) named `collision...`, `..._col` or `..._collision` when the file has any (those are never drawn: a few boxes are cheaper and smoother than the visible mesh), else a box round the model (2026-12-16; the model's settings file's `Collision` picks: see [Model settings files](#model-settings-files-type-thumbnail-collision-destroyable-lights)). Saved with a custom level as `"models"` in level.json: `[ { "id", "model", "pos": [x, y, z], "rot": [yaw, pitch, roll] (left out when 0), "scale" (left out when 1), "solid" (left out when true) }, ... ]`, put back at the level's start, gone at its end. 256 at most.
Model axes as Blender's glTF export writes them (+Y up, +Z forward, 1 unit = 1 m); its origin is the spot (the Rogue Blender add-ons put it at the bottom middle). Vertex colours (COLOR_0, e.g. the add-ons' "Baked shading") are read: a part with them is drawn with them instead of our sun light; parts without get the sun as weapon models do. **Normals** (2026-12-17, BUGS 2.141): the file's own NORMAL (smooth or split / flat, the node's turn and scale applied, mirrored nodes too); a mesh without NORMAL gets flat ones (one per triangle, as glTF asks: export normals for smooth shading). The sun is the level's (its direction), one-sided: the side facing it lit, the far side at the ambient, both in a custom level's own light colours (`env.light`, as the game's models); the normals also go to the lighting engine's lights. 20,000 triangles per file at most, textures scaled to powers of two up to 512.
Level editor: OBJECTS > CUSTOM MODELS has one button per model `Type` that has models (BUILDINGS, LIGHTS, PROPS, SHIPS, TURRETS, VEHICLES, DEBRIS; 2026-12-16), each opening its own list with one row per .glb file (the model's `Thumbnail` as its picture, else the TAKE PICTURES one), like the other OBJECTS kinds (2026-12-09: "no add, it's redundant"): click places it ahead of the camera, drag it onto the world to place it where you let go (on the height grid when GRID is on); TAKE PICTURES in OBJECTS takes their pictures too (`images\pics\glb_<name>.png`). In level edit they are handled as objects (`placed_models_edit.cpp`): click selects one (an amber box; its panel on the right, where an object's goes: Solid, Move / Rotate / Scale, Delete, Deselect), drag or G moves it, R turns it, S scales it (X / Y / Z lock an axis, click / Enter keeps, right click / Esc puts back); its right-click menu has SOLID (on / off) and DELETE. A custom turret / vehicle is named by its model's `Name` in the object panel, hover text, EDIT STATS (`stats.object` name) and cutscene lists. No settings window (2026-12-17: it had MODEL, SIZE, TURN, TILT, ROLL, SOLID, MOVE HERE, UP / DOWN, DEL and a list; to swap a model's file, DELETE it and place the other). Left Ctrl + C / V copies / pastes one (`clipboard.lua`). A custom turret / vehicle (an Entity block) is a game object: the object panel on the right (Move / Rotate / Scale, Delete) and the object right-click menu.

| Function | What it does |
|---|---|
| `placed.add_model{model =, x =, y =, z = [, yaw = 0] [, pitch = 0] [, roll = 0] [, scale = 1] [, solid = true] [, brightness = 1]}` | A new one (`model` = the file name without .glb). `brightness`: its lit colours x this (0 - 4; 0.8 a little darker), saved in level.json when not 1 (2026-12-10). `at_pointer = true` in place of x, y, z: where the free camera's mouse pointer meets the ground (worked out the next frame; 300 along the pointer until then or with no ground; the OBJECTS panel's drag-drop). Degrees: yaw 0 faces +z, 90 faces +x (as `world.spawn`); pitch + tips the front up; roll leans it. Its id, or `nil, why` (no such file, no position, 256 already) |
| `placed.set_model(id, {any of model, x, y, z, yaw, pitch, roll, scale, solid, brightness})` | Changes one. `true`, or `false, why` |
| `placed.remove_model(id)` | Deletes one (not its file). `true` when there was one |
| `placed.list_models()` | `{ {id, model, x, y, z, yaw, pitch, roll, scale, solid, brightness}, ... }` |
| `placed.get_selected_model()` | The editor's selected one's id (or `nil`), and how many clicks picked one so far (the panel opens when it changes) |
| `placed.set_selected_model(id or nil)` | Selects one in the editor (`nil`: none) |
| `placed.show_models([on])` | The editor's squares shown and clickable (`models.lua`: level edit only). Returns whether they are |
| `placed.model_files()` | The .glb names found, sorted |
| `placed.model_info(name)` | `{triangles, parts, textures, radius, height, bottom}` (reads the file: metres round its origin, its height, lowest Y), or `nil, why` |

#### Model settings files: Type, Thumbnail, collision, destroyable, lights

Added 2026-12-16 (ported from ModdedAPI, confirmed there: the per-type lists and models no longer sinking when moved;
the rest built there but not confirmed one by one). `model_settings.cpp`, `model_damage.cpp`; research
`API\research\custom-model-settings_working_feature\docs\MODEL-SETTINGS.md`.
Each model has its own settings in **`<name>.json` beside `<name>.glb`**, the names matched in any case (`tankDroid.json` is
`tankdroid.glb`'s; 2026-12-17) (`objects\models\` next to red_two.exe, a mod's,
the custom level's own). A mod's file goes over the exe folder's and the level's own over both, key by key (a map's copy
wins). The game writes a default file for every .glb in the exe's `objects\models\` and in the loading custom level's
`objects\models\` that has none (never over an edited one; not for `*_dead` models). A file written before a key was
added (`Type`, `Thumbnail`) gets only that key added after `Name`, the rest kept as it is (a file with comments is left
alone). Keys the game doesn't know (a block such as `"Entity"`) are kept and ignored. Keys (any case), defaults:

```json
{
    "Name": "Imperial Building",
    "Type": "building",
    "Thumbnail": "",
    "Collision": "auto",
    "Destroyable": "no",
    "Health": 500,
    "Team": "any",
    "DeadModel": "",
    "DeathEffect": "building_explode",
    "DeathEffectScale": 0,
    "OutputsLight": "yes",
    "LightColour": [1, 0.85, 0.6],
    "LightRadius": 400,
    "LightBrightness": 1.5,
    "LightCone": 40,
    "GlowSize": 1
}
```

| Key | What it does |
|---|---|
| `Name` | Shown in lists (`""`: the file name, "imperial_building" -> "Imperial Building") |
| `Type` | Which window of the level editor's OBJECTS > CUSTOM MODELS it is in: `building`, `light`, `prop`, `ship`, `turret`, `vehicle`, `debris` (anything else: building). Written `light` for a model with `_light` / `_glow` markers. `ship` also holds Rogue Leader's own low-poly ships |
| `Thumbnail` | Its picture in that list: a `.png` beside the `.glb` (a name, or a path below that folder), made by the model's author; `.png` may be left out (`"cargobox_thumbnail"`) and the name matches the file in any case (2026-12-17). `""`: `<name>.png` beside it when there is one (written so when it is there), else `<name>_thumbnail.png`, else the editor's TAKE PICTURES picture |
| `Collision` | `auto`: the model's collision parts (objects named `collision...` / `..._col`) when it has any, else a **box** round it. `box`: always the box. `mesh`: its own triangles (exact shape). `none`: nothing hits it. `rl:` / `rs:` disc models default to `mesh` |
| `Destroyable` | `yes` / `no` (`true` / `false` too). Shots that hit it (lasers, the game's bombs and missiles) and blasts in reach (torpedoes, cluster missiles, the orbital bombardment, `fx.blast`) take off health. Ion shots do nothing |
| `Health` | Hit points (a laser shot takes about 10 - 25) |
| `Team` | `any`: every shot hurts it. `rebel`: rebel shots don't. `imperial`: imperial shots don't |
| `DeadModel` | What stands there once destroyed. `""`: `<name>_dead.glb` when there is one, else it is gone; `"none"`: gone; or a model name. The dead model has its own collision (its own file, default box) |
| `DeathEffect`, `DeathEffectScale` | An effect file (`objects\effects\`, default `building_explode`: a blast, fireballs, a flash, smoke going up), `"none"`: none. Scale 0: by the model's size |
| `OutputsLight` | `yes` / `no`: its `_light` and `_glow` markers shine (below) |
| `LightColour`, `LightRadius`, `LightBrightness`, `LightCone` | The `_light` markers' colour (0 - 1, 0 - 255 or `"#ffd9a0"`; a colour word in the marker's name wins), reach (world units, x the placed size), strength, and a flat one's cone (degrees from its middle) |
| `GlowSize` | The glow sprites' size x this (a `_glow` marker's: 1.5 x its radius; a `_light` marker's: 3 model units) |

**Markers**: objects in the model with **`_light`** or **`_glow`** in their name, first or last (`lamp_light`,
`_light_lampPost`, `roof_red_beacon_glow`; Blender's `.001` endings and a plural `_lights` / `_glows` fine; `lamp_lightpole` is not one). They are never
drawn and have no collision.
- **`_light`**: a light of the lighting engine at its middle (custom levels with `"lighting"` on in graphics.json). A
  **flat** one (a triangle or a plane) shines the way its face points (its normal: flip it in Blender to turn the light
  round), as a cone: a pool of light where it meets the ground. Any other shape (a small cube) shines all round. A glow
  sprite shines on the spot too, in the glow colour nearest `LightColour` (or the colour word in its name), `GlowSize` x
  its size.
- **`_glow`**: one of the game's glow sprites at its middle (every level), 1.5 x the marker's radius (half its largest
  side) x the model's scale, at least 1 unit, x `GlowSize`: a small beacon a small glow, a band of windows a big one.
  Markers whose glows land on one spot (one band of windows split into several meshes) make one glow, not several added
  up; a glow bigger than a lamp's (8 units) is dimmer the bigger it is and barely grows with distance (2026-12-17). For lit windows, Emission (below) gives a real
  glow instead. Words in its name: colour `white` (default),
  `blue`, `green`, `red`, `yellow` / `amber` / `orange`; blink `beacon` (slow pulse), `strobe` (quick flash), `blink`
  (on / off), else steady.
A destroyed model's markers go out (its dead model's own markers shine instead). Custom vehicles and turrets (skins on
game objects) and the player craft's skin (`player.skin`) shine theirs too (2026-12-17), turning with their head and
barrel, each as its own settings file's `OutputsLight` says; a dead skin's go out.

**Lit by the level**: custom models are drawn before the lighting engine's pass, so its lights (lamps' `_light` markers,
explosions, laser bolts, engine glows, `light.add`) and sun shadows fall on them as on the game's own models. Effect
models (`rs:` shockwaves) are drawn after it, unlit. **Emissive materials**: a glTF material's `emissiveFactor` (Blender:
Emission) makes those parts that bright whatever the light; at full (1) they are drawn full bright (a lamp's lens, lit
windows). They also glow (2026-12-17): the emission (`emissiveFactor` x Emission Strength
(`KHR_materials_emissive_strength`) x 0.25, through its `emissiveTexture` where it has one: only the lit spots) goes
into the bloom like a [glow mask](#glow-masks), a soft halo round the lit spots that hides behind what is in front.

Health lives only while a level is played: in level edit (after STOP, STOP SCENE) every model is whole again.

| Function | What it does |
|---|---|
| `placed.get_model_settings(name)` | `{name, type, thumbnail (the picture's full path; nil none), collision, destroyable, health, team, dead_model, death_effect, death_effect_scale, outputs_light, light_colour {r, g, b}, light_radius, light_brightness, light_cone, glow_size, from_file, markers = { {name, kind "light" / "glow", x, y, z [, dx, dy, dz]}, ... }, entity}` as used (`entity`: the [Entity block](#custom-entity-models-host--skin) as `{host, side, scale, offset, turn, health, fire, head_speed, tilt_min, tilt_max, turn_min, turn_max, guns, hide_host, quiet, turn_all, gun}` (`gun`: its `Gun` file, nil none) (`guns`: its Gun* keys by `weapon.get_gun_stats` names, `{burst = 1, burst_gap = 1.75, ...}`), `nil` none) (the file over the defaults), or `nil, why`. Was `placed.model_settings` in ModdedAPI |
| `placed.get_model_health(id)` | `health, max, destroyed, destroyable` of a placed model (`nil` when there is no such id). Was `placed.model_health` |
| `placed.damage_model(id, amount [, by_player])` | Takes `amount` off. `true`, or `false, why` (not destroyable, already destroyed, level edit) |
| `placed.repair_model([id])` | Whole again, its own model back (no id: every one) |

Events: `events.on("model_hit", function(e))` with `e = {id, model, damage, health, by_player, x, y, z}` (each hit; `x, y,
z` where it was hit) and `events.on("model_destroyed", function(e))` with `e = {id, model, by_player, x, y, z}` (`x, y, z`:
its middle).

```lua
events.on("model_destroyed", function(e)
    print(e.model .. " destroyed" .. (e.by_player and " by you" or ""))
end)
```

#### Custom entity models (host + skin)

Added 2026-12-16 (STATUS step 8b, build order 1-3: turrets), `entity_skins.cpp` + `weapon_models.cpp`; plan and
decisions: `API\research\custom-entity-models\PLAN.md`. A custom `.glb` that **behaves as a real game entity**: a game
object of a host class (the **host**) wears the model (the **skin**). The host's own model is not drawn (its sounds,
update, AI, guns, team, radar, lock-on, damage, death and mission goals all stay the game's own); the skin is drawn at
the host's matrix, lit as the placed models. **The hit box is the host's collision** (a Hoth turret's, whatever the
skin's size). Test: `debug\range_tests\skin_turret` (Test Range).

**Moving entities: vehicles** (2026-12-17, build order 6; the map `my_missions\jade_moon_tank_test`, test
`debug\range_tests\skin_tank`). `"Host": "vehicle"` is an AT-PT (0x9D) wearing the model: it drives, turns and climbs
as the AT-PT walks (on the ground, at its own speed), so `control.take` / `control.walk_to` / `control.look_at` /
`weapon.fire` drive it (`speed` option: any pace), the editor's paths move it, and left to the game's AI it aims and fires
by itself. Its head joints (the AT-PT's head yaw and pitch, whoever sets them: its AI or control) turn the skin's `_head`
(yaw) and `_barrel` (pitch), so the skin aims where the AT-PT's gun aims, and every bolt leaves the skin's next `_muzzle`
(the AT-PT's own gun has no AiGunAimFix: the bolt fire itself is moved, for any skinned host). Its legs are never drawn
(the host's draw is skipped), its lamps and searchlight neither (the host's model lights are left out with its draw),
and with `"Quiet": true` (a vehicle's default) its own sounds are muted: no foot steps (nor their dust), no servo hum;
its gun's shots are still heard (they play at the muzzle). It dies the AT-PT's way (explosion, scorch mark): the skin
shows its `DeadModel`, else nothing. On a path the AT-PT rides in the game's cutscene mode, so it neither aims nor
fires there (the head stays as it was): drive it with `control.*` to fight on the move. With `"TurnAll": true` (a
vehicle's default, 2026-12-17) its head turns all the way round, past the AT-PT's head limits: under `control.*` the head
yaw wraps (`turn_all`; `look_at` a point behind it turns the head round over the tail, the short way), and while the
game's AI aims it the skin's `_head` turns toward the AI's target at `HeadSpeed` (0: 120 deg/s), so its muzzles and
bolts face the target (the hidden AT-PT's own head keeps its limits; whether its AI fires past them is untested). While its
AI aims (2026-12-17), the skin's `_barrel` pitches from the skin's first `_muzzle` up or down to the AI's target, within
`TiltMin` / `TiltMax` (both 0: -20 to 80 degrees, so it reaches a craft overhead; the AT-PT's own head stops at 30) at
`HeadSpeed`; no target: back toward the AT-PT's own head pitch. A skin with no `_barrel` part still aims its shots: each
muzzle's shot way takes that pitch (the gun mesh stays level: name the gun's object `..._barrel`, under the `_head`, with
the `_muzzle` under it, to see it tilt). Under `control.*` the head pitch is control's (`pitch_up` / `pitch_down`). The
stock AT-PTs are untouched.

**Flying ships** (2026-12-22, build order 5, untested in game; `ship_parts.cpp`). A ship host (`"Host": "ship"`, `fighter`,
`interceptor`, `bomber`, or a craft's class id) is a real AI fighter wearing the model: the game's own flying, attacks, flight groups,
paths, radar, lock-on, kills and wreck. While it flies, the model's marker objects work by their names:

| Word | What it does |
|---|---|
| `_glow` | an engine: its glow sprite grows and brightens with the ship's speed (model Type `ship`; a name with `beacon`, `strobe` or `blink` stays a plain light) |
| `_muzzle` | where its laser and ion bolts leave, in turn, with the game's muzzle flash |
| `_secondary` | where its missiles, torpedoes and bombs leave, in turn (none: the host's own place) |
| `_contrail`, `_contrails` | a wingtip: a thin white trail while it moves (the game's own missile trail; 48 at once at most) |
| `_smoke` | a gun: a puff as it fires, thinner ones for a second after its last shot. Each goes with the `_muzzle` nearest to it. The puff is the Entity's `"FireSmoke"`: an effect file (`objects\effects\`), default `gun_smoke`, `"none"` off |
| `_light`, `_lights` | a ship light, as the X-wing's (`mods\ship_lights`, not the lamp post's glow): a headlamp with a beam and a light cone the way a flat one faces (any other shape: forward), or the look its name asks for (`nav`, `strobe`, `beacon`, `steady`, a colour). On where the map's LEVEL LIGHTS are; Insert = your own craft's |

They are spots: never drawn, no collision, and an object whose origin was left on the model's centre counts from its mesh's
centre. All of them take a plural `s`. The craft you fly (`player.skin`, `crafts.add_variant`) gets the glow, contrails and gun
smoke too; its secondaries leave from the craft file's own hardpoints. A TIE host shot down throws no TIE wing pieces: it
goes down or blows up whole. The hit box is the host's.

**Part names** (Blender object names, any case: the word after a `_` or at the name's start, not run on into more letters: `turret_head`, `muzzle_1`, `gun_muzzle.001`; not `_header`; children ride their parent):

| Word | What it is |
|---|---|
| `_base` | the body |
| `_head` | turns (yaw) round its own origin and up axis: on a turret host it follows the turret's turn (+0x244) |
| `_barrel` | points (pitch) round its own origin and side axis: on a turret host it follows the tilt (+0x248), which the turret aims from the skin's first `_muzzle` (a tall or scaled skin aims from its own barrels, not the hidden host's low gun, BUGS-AND-FIXES 2.156), on a walker host its aim (`TiltMin` / `TiltMax`); put it under the `_head` so it turns with it, the `_muzzle` under it. A skin with none: its muzzles' shot way takes the pitch (the mesh stays level) |
| `_muzzle` | where a shot leaves (an empty or a small object; never drawn, no collision); its forward (+Z in glTF, -Y in Blender) is the shot's way. Several muzzles fire in turn, one per shot. A small object whose origin was left away from it (on the model's centre) fires from its mesh's centre; a mirrored copy (negative scale) of a forward muzzle fires forward too (BUGS-AND-FIXES 2.153) |
| `_glow`, `_light` | markers, as for placed models (see Model settings files) |
| `_secondary`, `_contrail`, `_smoke` | flying ships (above) |

**The model's json** (`<name>.json` beside the `.glb`, Model settings files) gets an `Entity` block; without one the
model stays scenery:

```json
"Entity": {
  "Host": "turret",       // turret (Hoth turret 0x44) | vehicle (AT-PT 0x9D) | a class id "0x38" | a ship (when imperial):
                          //   ship (Y-wing 0x6F / TIE 0x23), fighter (X-wing 0x6E / TIE 0x23),
                          //   interceptor (A-wing 0x6C / TIE interceptor 0x25), bomber (Y-wing 0x6F / TIE bomber 0x26)
  "Side": "imperial",     // rebel | imperial | neutral ("" / left out: the host's own). 2026-12-17: the object's own side
                          //   (targets, radar colour, friendly fire, kills; the EDIT STATS SIDE default): a SIDE chosen
                          //   in EDIT STATS wins and is saved; reset goes back to this one
  "Scale": 1,             // .glb units -> world
  "Offset": [0, 0, 0],    // the .glb's origin in the host's axes (x, y up, z forward)
  "Turn": [0, 0, 0],      // degrees x, y, z
  "Health": 0,            // 0: the host's
  "Fire": "laser",        // laser (the host's own bolts) | homing | proton | cluster | bomb | ion (weapon.set_gun_fire kinds)
                          // | a weapon file id (2026-12-17): its guns fire that file, as EDIT STATS WEAPON (its Base, Damage,
                          //   Speed and Model)
  "FireSmoke": "gun_smoke", // (2026-12-22) ships: the effect file its "_smoke" spots puff ("none": off)
  "HeadSpeed": 0,         // turrets: degrees a second (0: the host's)
  "TiltMin": 0, "TiltMax": 0,   // turrets: degrees (both 0: the host's); walker hosts (vehicle, 2026-12-17): the
                                // barrel's limits while its AI aims (both 0: -20..80)
  "TurnMin": -180, "TurnMax": 180, // turrets (2026-12-17): degrees either side of its placed facing; left out: the host's
                                  // (the Hoth turret: -55..55); both 0 or 360 apart: all the way round
  "GunBurst": 1, "GunBurstGap": 1.75, "GunRandom": 0, // its guns (2026-12-17): any stats.set_object Gun* key (GunRange,
                          // GunCone, GunBurst, GunShotGap, GunBurstGap, GunRandom, GunAmmo, GunAimAssist, GunLead); left out:
                          // the host's. A turret's volley every BurstGap + about 0.25 s (1.75: every 2 s)
  "HideHost": true,       // false: the host is drawn too (lining a skin up)
  "Quiet": true,          // (2026-12-17) the host's own sounds muted (foot steps, servos, loops); its shots still heard.
                          // Default: true for "vehicle", false otherwise
  "Gun": "gun_tank_green",// (2026-12-17) a gun file (objects\weapons\<id>.json, the level's own first), as the stats key Gun
                          // and MAKE NEW GUN: its LaserLook (the bolts' colour), MuzzleFlashLook / Size / Time,
                          // MuzzleBlast*, LaserWidth / Length / Speed, Damage, WeaponROFScale, Gun* keys; set after the
                          // other keys (its fields win). A gun file: {"Id": "<id>", "Base": "ai_gun", "LaserLook": "green"}
  "TurnAll": true         // (2026-12-17) walker hosts (vehicle): the head turns all the way round (see above). Default:
                          // true for "vehicle"; false: the AT-PT's head limits
}
```

Parts follow the host's aim on turret hosts (turn / tilt) and walker hosts (`vehicle`: the head joints); a ship host
moves the whole model (no posed parts). A dead host (its
health down to 0, or gone; a ship once it has crashed or blown up) shows the model's `DeadModel` (`<name>_dead.glb` when there is one), else nothing, and its
muzzles stop. The bolt, its blast, its sound and its muzzle flash start at the skin muzzle the shot leaves (2026-12-17:
the flash, the game's WPNLaserNozzle, follows that muzzle while it lives, the turret's and the vehicle's alike; its size
is the host gun's: a scaled-up skin wants `MuzzleFlashSize` in its `Gun` file, e.g. 3 for the AT-PT's 0.4). The Entity's `"Gun": "<weapon file id>"` is what gives the model its gun file; a weapon file's own `UsedBy` is only a label and attaches it to nothing. Saved with a custom level as `"entity"` on the object (level.json
`objects`), kept through Play / Stop. The level editor (2026-12-17, build order 4): OBJECTS > CUSTOM MODELS places a
model whose json is Type `turret`, `vehicle` or `ship` and has an Entity block as a live entity (its host class wearing
it, `world.spawn{entity = name}`, asleep until FLY / FLIGHT TEST, selected and edited as any placed object); every other
model is still placed as scenery (`placed.add_model`, level.json `models`).

| Function | What it does |
|---|---|
| `world.spawn{entity = "<model>", ...}` | Makes the json's `Host` class (or `class`, when given) and puts the skin, side, health, fire kind and turret numbers on it once made. Every other spawn field as usual (`act = true`: it fights at once; `from = 3`: the Hoth turret's record from Hoth). `false, "entity: why"` when the model or its Entity block is missing or wrong |
| `world.set_skin(h, model [, {scale, offset = {x, y, z}, turn = {x, y, z}, hide_host}])` | Any object (a `world.spawn` handle, a game handle or an address) wears `objects\models\<model>.glb` from now on (`hide_host` default `true`). Again: replaces it; `world.set_skin(h, nil)` takes it off (the host is drawn again). `true`, or `false, why` (no such object / model, 32 skins at most). Logged with the tag `skin` |
| `world.get_skin(h)` | `{model, scale, offset, turn, hide_host}`, or `nil` (none) |
| `world.set_skin_part(h, part, {yaw, pitch, roll})` | Turns a part, degrees, round its own origin (yaw +: toward the model's +X, pitch +: its nose up, roll round its forward). `part`: a node name (`"turret_head"`) or a word (`"head"`, `"barrel"`, `"base"`: every one of them). `nil` instead of the angles: back to the host's aim. `true`, or `false, why` |
| `world.get_skin_part(h, part)` | `{yaw, pitch, roll, own}` now, degrees (`own`: set by `world.set_skin_part`, else the host's aim), or `nil, why` |
| `world.get_skin_nodes(h)` | `{ {name, kind, x, y, z, dx, dy, dz}, ... }` in the world now, posed as drawn: each `_base` / `_head` / `_barrel` (its origin; `dx, dy, dz` its forward), `_muzzle` (where and which way the next shot goes), `_secondary` / `_contrail` / `_smoke` (kinds `secondary`, `contrail`, `smoke`) and `_glow` / `_light` marker. Empty without a skin |
| `world.get_ship_lamps(h)` | `{ model = "<model>", {name, x, y, z, nx, ny, nz}, ... }`: a flying custom ship's `_light` markers in its own axes (right, up, forward; `n`: the way it shines), ready for `light.add`; `h` may be `"player"`. No entries when its file says `OutputsLight` no; `nil` when it is not a custom ship (model Type `ship`) or has none |

```lua
-- a blockout turret 200 ahead that fights you at once
local p = player.position()
local a = math.rad(p.yaw)
world.spawn{ entity = "skin_turret", from = 3, act = true, ground = true,
             x = p.x + math.sin(a) * 200, y = p.y, z = p.z + math.cos(a) * 200, yaw = (p.yaw + 180) % 360 }
-- any object can wear a model: a held Hoth turret, its head turned by hand
world.set_skin(h, "skin_turret")
world.set_skin_part(h, "head", { yaw = 90 })
```

#### Rogue Leader's own ships as low-poly decoration ("rl:" names)

Added 2026-12-10 (lots of Star Destroyers, plus Home One and Mon Cal cruisers, as pure decoration: no guns, no AI,
nothing, low poly), 🟡 unbuilt. `rl_import.cpp`; research and numbers in `API\research\low-poly\LOW-POLY.md`.
`"rl:<model>[@<detail>]"` works wherever a model file name does (`placed.add_model`, a weapon file's `Model`, ...). It is a
model of the game's own level packs, made into a .glb from **the disc Red Two runs from** the first time it is named. That
happens on a thread of its own (well under a second a model; the very first time also the disc's asset index, a few seconds),
into `<user folder>\imported\rogue_leader\<model>@<detail>.glb`. The file is kept until the converter or the disc changes.
Nothing made there may be shipped: pack_r2mod refuses it, so a mod names `"rl:..."` instead.

| Name | What it is |
|---|---|
| `rl:stardest@low` | The Star Destroyer, about 5,000 triangles (the disc's has 137,000; 64 % of them greebles on 2.7 % of its surface), textures at most 512 |
| `rl:gfxcalamariheadquarter@low` | Home One, about 3,000 triangles (18,700 on the disc) |
| `rl:gfxcalamaricruiser@low` | The Mon Cal cruiser, about 3,000 triangles (22,000 on the disc) |
| `@far` | Any of them at about 800 triangles (the Star Destroyer about 1,100), textures at most 256 |
| `@full` | The most detailed LOD as the disc has it. Refused over 20,000 triangles (the Star Destroyer) |
| `@lod1` | The game's own second LOD (Home One 8,400, the Mon Cal cruiser 8,000). None for the Star Destroyer |

Any model of the level packs works the same way (`rl:<its name>`, any case). Without `@` it is `@low`, and names are kept
in lower case (`"rl:StarDest"` is saved as `"rl:stardest@low"`). Simplified with meshoptimizer: one part a material. Small
parts are pruned first, and triangles are shared by surface area. Texture seams are kept, so the uvs are not smeared
(BUGS-AND-FIXES 2.36). Only each material's first texture is drawn; a hull's second, I4 panel map is multiplied in as its
average (the SD's hull 0.74, the Mon Cal hulls 0.65-0.66), and layers hidden under others are dropped (BUGS-AND-FIXES
2.37). Too dark or too bright for a scene: `brightness` on the placed model (`placed.add_model{..., brightness = 1.3}`).
- **Placed:** `placed.add_model{model = "rl:stardest"}` works at once. The square shows straight away and the ship is
  drawn once its file is made. It is **not solid** unless you pass `solid = true` (level.json then saves `"solid": true`).
- **Distance swap:** a placed `X@low` draws its `X@far` sibling (made with it) beyond 6 x its radius x graphics.json
  `model_lod_distance`. With the default 2.0 that is about 11,000 units for the Star Destroyer. `"off"` never swaps. It
  works for any placed model whose name ends in `@low` and that has an `@far` sibling. Back to `@low` only inside 0.85 x
  that distance (no flipping at the line). All model textures are drawn mipmapped (2026-12-10: without, far ships sparkled).
- **Level editor:** OBJECTS > CUSTOM MODELS lists STAR DESTROYER / HOME ONE / MON CAL CRUISER (LOW POLY) first, once the
  disc's asset index says the disc has them (`models.lua` `RL_SHIPS`, rows in `object_edit.lua`).

| Function | What it does |
|---|---|
| `rl.import(name)` | Starts making `name` (`"stardest"`, `"rl:gfxcalamaricruiser@far"`). Returns `"rl:<model>@<detail>", "ready"` / `"pending"`, or `nil, why` (not a name, no such model on the disc, more than 20,000 triangles). A `@low` also starts its `@far`. Not needed for `placed.add_model` or object files: they ask for it themselves |
| `rl.has(model)` | `true` / `false`: the disc's level packs have this model (no `rl:`, no detail, any case). `nil, why` while the asset index is still being built |

```lua
-- thirty Star Destroyers in a row, nose to tail, 1 km up
for k = 0, 29 do
    placed.add_model { model = "rl:stardest@low", x = (k % 6) * 1200, y = 1000, z = math.floor(k / 6) * 2000 }
end
```

### weapon.sonic_mine(x, y, z [, options])

Bursts the weapon mod's Rebel Strike sonic mine at a point, with no craft or torpedo (sonic_mine.cpp `burst`; 2026-12-10, trailer shots): it charges at once (Rebel Strike's 0.74 s: glow, pillar, columns, the game's sound ducked),
then booms (its ExplodeEffect, `sonic_xplo`) and its shockwave ring and kill band grow as from the weapon. Options:
`file` (the weapon file with the `Shockwave`, default `"sonic_mine"`), `up = {x, y, z}` (the ring's plane is across it;
default straight up), `owner` (a game handle, e.g. `world.info(h).handle`: spared with its side unless `friendly`),
`shape` (`"disc"` / `"sphere"`), `friendly`. Works in the editor's edit mode too (no player craft needed); timed in
real seconds. `true`, or `false, why`. Added 2026-12-10, untested.

### The bolt_puffs mod

`mods\bolt_puffs` (MODS > MODS INSTALLED): sets `LaserEnd` on every player craft and AI laser file. Settings:
effect (Rogue One laser blast (default since 0.2.0, 2026-12-22, the `laser_blast` effect file: OBJECT-JSON.md "Our own flipbooks"), black smoke + sparks (the `laser_smoke` effect file: l03's flak smoke), ground-hit smoke puff, fireball, sparks, both), size, whose bolts (everyone's, yours, the AI's), also on hits, random (only some
bolts explode) with how often (5-95 %, default 50; sets `LaserEndChance`), bang sound.
Turned off, nobody's bolts change.

### The hull_hits mod

`mods\hull_hits` (Better Hull Hits, 2026-12-23): on every `object_shot` it plays one of its effect files out of the hull,
riding the object: `hit_fighter` (bound radius up to 25), `hit_armor` (walkers, guns, buildings), `hit_hull` (from 120) with
now and then `hit_hull_big`, and `hit_ion` for ion shots. At most 8 a frame, none further than 4000 from your craft. The
game's own sparks stay. Settings: size, how often, hits on your craft, ion lightning, capital ship breakthroughs.

### Random explosion pictures: fx.explosion_looks([options])

Every explosion fireball in the game (ship deaths, probe droids, the `puff` bolt end) plays the same 39 pictures, only
turned at random. With this each fireball picks one of your pictures at random instead, or keeps the game's own.
`fx.explosion_looks{ textures = {"ship_blast_1", "ship_blast_2"}, frames = 36, columns = 6, original = 0.3 }`:
`textures` = names of `objects\textures\<name>.png` (at most 32; a flipbook grid, at most 1024 x 1024), `frames` and
`columns` of that grid (defaults 36 and 6), `original` = the share that keeps the game's own look, 0..1 (default 0.3).
Paint fire on **black**: the picture is added onto the scene, so black shows nothing. The frames are stretched over the
fireball's own life; size, speed, light and sound stay the game's, and it follows slow motion.
`true`, or `false, why` (an unknown picture). `fx.explosion_looks()` gives the game's own back; so does a Lua reload.
The `ship_explosions` mod uses it with 8 fireballs. Added 2026-12-22.

### Laser bolt glow: fx.bolt_glow([options])

Every flying bolt gets a soft glow drawn by the engine (`src/runtime/bolt_glow.cpp`): a wide halo, a bright inner glow,
a glow ball at its head and a thin white core, in the bolt's own colour (green, red, ion blue, pink, or a weapon's
`LaserLooks` colour), added onto the picture. It fades with the bolt and never gets thinner than a few pixels, so far
bolts glow too. The bolts' light (lighting engine, custom levels with lighting on) gets brighter by `light`.
(The game draws its bolts after the bloom pass, so glow masks can't give them a halo.) Off until a mod turns it on;
back off when Lua reloads. Added 2026-12-08, 🟡 untested.

```lua
fx.bolt_glow({ on = true, strength = 1.5, width = 1, light = 2, who = "all" })
local now = fx.bolt_glow()   -- { on, strength, width, light, who }
```

| Option | Meaning |
|---|---|
| `on` | `true` draws the glow |
| `strength` | 0-4 (1 default): how bright the glow is |
| `width` | 0.2-5 (1 default; 1 = an inner glow about 3 world units wide, the halo about 8) |
| `light` | 0-5 (1 default): the bolts' light brightness x this |
| `who` | `"all"`, `"player"` (your bolts) or `"ai"` |

The `laser_glow` mod (`mods\laser_glow`, MODS > MODS INSTALLED) turns it on with settings: glow strength, glow width and
bolt light, one set for the ground (defaults 0.2 / 0.3 / 1) and one for space (0.5 / 0.5 / 2: the original space missions,
and a custom level above its cloud layer), and whose bolts.

## Distant battle fire

The game's background battles: the far-off laser fire and explosions you see but never fly into. Each level with
one has a single effect object (the game's `FXHarvey` classes, made at level load by `FxHarveyCreate?` 7FC7F2D0 and run
by `FxHarveyUpdate` 7FC7F4EC). Added 2026-12-14 (thread "Decode and hook Endor's distant laser fire"), 🟡 unbuilt;
research: `API\research\endor-distant-fire\ENDOR-DISTANT-FIRE.md`.

| `kind` | Levels | What it does |
|---|---|---|
| `"endor"` | 9 (Battle of Endor) | Second part only (after the second cutscene): 6 guns round (-3800, 6700, 11700), up to 4000 away, while that spot is in view; green bolts in bursts of 3 with the green muzzle blast; far explosions round the same spot (`explosions`); flak bursts round you while 10+ fighters swarm the rebel fleet (`flak`) |
| `"ds1"` | 1, 10, 15, 16 (Death Star surface) | 8 surface guns 1000-3000 ahead of the camera, firing up; flak round the camera |
| `"bespin"` | 8 | Second part only, near (1045, 0, 470): 8 surface guns, flak |
| `"razor"` | 5 | Explosions on the Star Destroyer and the other ship (no guns) |

The bolts are harmless (no damage, no shooter). A gun lives 1-3 s and goes out once it is out of view.

### fx.get_distant_fire()

The level's battle and the settings in use, `nil` when the level has none (or between levels):
`kind`, `on`, `explosions`, `flak`, `every_part`, `guns` (how many may fire), `max_guns`, `active` (firing now),
`center` (`{x, y, z}`; Endor and Bespin), and for the gun kinds `radius`, `look`, `width`, `length`, `speed`, `burst`,
`blast` (the game's: 4000, 0, 0.62, 100, 800, 3, 0).

### fx.set_distant_fire(settings) / fx.reset_distant_fire()

Changes the battle; keys left out keep their value. Returns `true`. The settings last until the next level loads (a
new level starts with the game's own battle) or Lua reloads; set them in `mission_start` / `level_start`.

| Key | | Default |
|---|---|---|
| `on` | the guns fire (false: every gun stops at once) | `true` |
| `explosions` | Endor's far explosions, Razor's explosions | `true` |
| `flak` | the flak bursts round the camera (Endor, DS1, Bespin) | `true` |
| `every_part` | Endor / Bespin: also in the other parts of the level (and a custom mission on their host) | `false` |
| `guns` | how many of the guns may fire (0 .. 6 Endor, 8 DS1 / Bespin) | all |
| `center` | `{x, y, z}`: Endor's battle (guns and explosions move there); Bespin's zone the camera must be near | the game's |
| `radius` | Endor: how far from the centre a gun stands (0..100000) | 4000 |
| `look` | bolt look 0 green, 1 red, 2 ion blue (with its glow ball), 3 pink, 4 large pink, 5-7 the custom colours (`LaserLooks`) | 0 |
| `width`, `length`, `speed` | the bolts (they fly 2 x speed far) | 0.62, 100, 800 |
| `burst` | shots a burst (1..50; 0.4 s apart, 0.75-1.75 s between bursts) | 3 |
| `blast` | muzzle blast 0 green, 1 red, 2 blue, 3 pinky red | 0 |

A changed look, size, speed or burst takes each gun at its next start (within 3 s).

```lua
events.on("mission_start", function()
    local b = fx.get_distant_fire()
    if b and b.kind == "endor" then
        -- the Empire fires back: red bolts, faster, the battle right over the two Star Destroyers
        fx.set_distant_fire{ look = 1, blast = 1, speed = 1400, center = { -2000, 5200, -9000 }, every_part = true }
    end
end)
```

### fx.distant_shot(x, y, z, dx, dy, dz [, options])

One harmless bolt from (x, y, z) towards (dx, dy, dz), next frame, as a background gun fires it: your own distant
battles anywhere (custom levels too). Options: `look` (0-7, default 0), `width`, `length`, `speed` (0.62, 100, 800),
`blast` (muzzle blast kind 0-3, -1 none; default 0), `blast_size` (8). At most 32 queued a frame; `false` when the
direction is 0 or the queue is full. Only in a mission (no bolts outside one).

### events.on("distant_fire", function(e))

Every bolt a background gun fires (handed over the next frame): `x`, `y`, `z` (the muzzle), `dx`, `dy`, `dz` (unit),
`look`, `speed`, `width`, `length`, `kind` (`"endor"`, `"ds1"`, `"bespin"`). `fx.distant_shot`'s own bolts are not
raised. Up to about 9 a second on Endor (6 guns, while the battle is in view).

```lua
-- a light flash at every far gun (custom levels with the lighting engine on)
events.on("distant_fire", function(e) fx.effect("spark", e.x, e.y, e.z, { scale = 3 }) end)
```

### Scorch marks on ships: fx.scorch

Black burn marks on any object's hull that ride it as it flies and turn, and stay until the level ends (or the object
is gone). Looks only: no texture is changed (every copy of a model shares one texture) and nothing is saved. Added
2026-12-20, ✅ confirmed working (2026-12-20). Code: `src/runtime/scorch.cpp` (marks, Lua),
`src/runtime/gfx/scorch_draw.cpp` (drawing), `gx_bridge.cpp` (marker `kScorchMagic` 0x5C5600 + slot, `kScorchEnd`
0x5C53D0), `terrain.cpp` hle_ModelDraw (brackets the draw of an object that has marks).

How it works: each mark is kept in the object's own frame (obj +0x84 rows, +0xA8 position). When the object's model is
drawn, the engine catches its triangles (camera space, as the bridge sees them) and draws the parts of them that fall
inside each mark's box again, with a procedural burn texture projected along the mark's normal (alpha blended, dark core,
sooty rim, a little noise; 4 shapes), pulled a hair toward the camera so it sits on the hull. A hot mark also gets an
additive orange glow that fades over `heat` seconds. The game's own burn marks (BurnMarkAdd 7FC806F8) are ground-only and
world-fixed, which is why ships never showed any.

| Function | What it does |
|---|---|
| `fx.scorch(h, t)` | A mark on object `h` (any handle: `world.spawn`, game handle, the events' handles) at the world point `t.x, t.y, t.z` (or `pos = {x, y, z}`), facing `t.nx, t.ny, t.nz` (or `normal = {x, y, z}`; the hull's normal there; none: from the object's middle out). `size` (world units across, default 4), `strength` (how black, default 1; hits add up), `heat` (seconds of glow, default 0), `glow_colour` (2026-12-20: that glow's colour, `{r, g, b}` 0-255 or `"#rrggbb"`, default orange; the B-wing focus cannon uses its beam's red), `life` (seconds, then a 2 s fade; 0 = until the level ends), `variant` (0-3, the burn's shape; default random), `angle` (degrees; default random). A new mark within 0.8 x size of an old one facing the same way makes the old one grow (up to 2.2 x its first size), darker and hot again instead. Marks are never dropped: when the object is full (`max_per_object`) a new hit joins the nearest mark the same way (2026-12-20). `true`, or `false, why`. The `object_shot` event's fields fit as they are |
| `fx.scorch_clear([h])` | Removes that object's marks (none: every object's). Returns how many went |
| `fx.scorches(h)` | Its marks where they are now: `{ {x, y, z, nx, ny, nz, size, strength}, ... }` (`{}` none) |
| `fx.scorch_settings([t])` | `max_per_object` (1-256, default 128; when full, new hits join the nearest mark: none is dropped), `colour` / `color` (`{r, g, b}` 0-255, the soot at a burn's rim; default about 61, 51, 43). Returns the settings now. Lua reload puts them back to the defaults (the marks stay) |
| `events.on("object_shot", function(e))` | A shot struck an object (HitSound 7FD50AFC, hooked): `e.handle`, `e.attacker` (-1 none), `e.x, e.y, e.z` (where it struck), `e.nx, e.ny, e.nz` (the struck face's normal), `e.type` (1 laser, 2 ion, 0 with no attacker = a crash; others: missiles, torpedoes, bombs, not yet named), `e.amount`, `e.class`, `e.by_player`. Comes for Star Destroyers too (they never go through ObjectDamage, so no `object_hit`), for their parts (shield bubbles, bridge, guns: each its own handle) and for crashes (type 6). Laser bolts' hits come too (their hit record is in the locked cache, 2026-12-20; BUGS-AND-FIXES 2.179). Nothing is queued until a mod listens; up to 512 a frame |

Limits (first version): up to 512 objects with marks; marks on moving parts (B-wing wings, turrets that turn) stay
where the part was when hit; a model drawn faded (the game's far-off fade queue) shows no marks; both sides of a thin
part may show a mark. The `scorch_marks` mod (`mods\scorch_marks`) puts a mark wherever a shot strikes: settings
for which objects (all / big / small), your craft, laser mark size, missile size x, ion hits, hot glow, darkness and
marks per object; **X** (test): marks 3 x as big on everything; X again: off and every mark cleared.

```lua
events.on("object_shot", function(e)
    if e.type == 1 then fx.scorch(e.handle, { x = e.x, y = e.y, z = e.z, nx = e.nx, ny = e.ny, nz = e.nz, size = 6, heat = 1.5 }) end
end)
```

## Player and mission data

What the player's craft and the mission are doing now, read only, and events for what happens in
play. Code: `src/runtime/lua_player.cpp`; where each value lives: `API\research\player-data\PLAYER-DATA.md`.
Added 2026-12-01, 🟡 not tried in game yet. The sample mod `mods\player_test` shows them (Left Ctrl + P
in a mission). Outside a mission every function gives `nil`.

| Function | What it gives |
|---|---|
| `player.get_health()` | `hp, max`: health now (can go below 0 while exploding) and full health (Advanced Shields adds 10 %) |
| `player.set_health(hp)` | Your craft's health now (above 0, at most 10 x its full health). `true`, or `false, why`. Added 2026-12-11 (API 2.0 phase 2), 🟡 untested |
| `player.destroy()` | Your craft blows up on the spot, its own way (CraftDestroy, as the debug Destroy, without its toast). `true`, or `false` with no craft. Added 2026-12-05 for kill zones (trigger zones), untested |
| `player.get_lives()` | Lives left (the game's counter: 3 at a mission's start) |
| `player.set_lives(n)` | Sets the lives counter now, 1-9 (a death at 1 ends the game, as the game's own last life does). Original missions only. `true`, or `false` and why. Added 2026-12-05 for Rogue Elites, 🟡 untested |
| `player.get_team()` | The player's side: `"rebel"`, `"imperial"` or `"neutral"`; `nil` when not flying. Added 2026-12-12, ✅ confirmed in game |
| `player.set_team(side)` | Puts the player on a side now: `"imperial"` (or `"empire"`, `2`) or `"rebel"` (`1`). Done the game's own way (as the Vader bonus missions): the craft's and its config's team plus the rebel / imperial tag the AI aims by, so enemies and friends swap and respawns keep it. The radar's red and green swap with it (every object, later waves too), as on the Vader missions. Lasts until the level ends. Missiles and wingman chatter stay as the level has them, and your wingmen stay on their own side. `true`, or `false` and why (player_team.cpp; API\research\decode-1212\DECODE-1212.md). Added 2026-12-12, ✅ confirmed 2026-12-12 (team + radar) |
| `player.get_state()` | The craft's state: a `playercraft_state` number (`FLYING`, `DESTROYED`, `DEAD`, `DOCKING`, `RESPAWN`, ...); 0 flying, 3 landing, 5 landed, 4 taking off ([`player.land` / `player.take_off`](#playerlandspot--options--playertake_off)) |
| `player.get_speed()` | World units per game second, from how far the craft moved (smoothed over a few frames) |
| `player.get_boost()` | `{ multiplier }` (1 normal, up to 1.5 boosting or with wings closed). A-wing, snowspeeder and T-16 also have `seconds` (0-15 since the last boost) and `ready` |
| `player.is_wings_closed()` | `true` when the X-wing's S-foils, the B-wing's wings or Rudi's hood are closed; `nil` for other crafts |
| `player.is_guns_on()` | `true` when the guns can fire (off with S-foils closed) |
| `player.get_ammo()` | `count, max` of the secondary weapon (torpedoes, bombs, missiles), or `nil` when it has none or it is unlimited |
| `player.set_ammo(n)` | The secondary weapon's count now (0 to its max). `true`, or `false, why` (no secondary weapon, or an unlimited one). Added 2026-12-11 (API 2.0 phase 2), 🟡 untested |
| `player.get_laser_power()` / `player.set_laser_power(x)` | The laser power bar, 0 to 1 (its charge: it climbs 0.5 a second while you don't fire; a shot at 1 is a full-power shot, then it drops to 0) / sets it. `nil` / `false, why` without a craft with lasers. Your playercraft file's `LaserChargeRate` (times the game's) changes how fast it climbs. Added 2026-12-11 (API 2.0 phase 2), 🟡 untested |
| `player.get_ion_charge()` / `player.set_ion_charge(x)` | The hold-B charged shot (Y-wing, B-wing, T-16, and since 2026-12-20 any craft with a `ChargedShot` mode, see [Hold-B charged shot](#hold-b-charged-shot-playerset_charged_shot-charge-events)): `charge, charging`: the charge 0 to 1 (1 = full, after the craft file's `ChargeTime`, 1.5 s; it starts once the button is held `ChargeStart`, 0.3 s) and whether it is charging now / while charging, sets the charge (0..1: fill it at once, or hold it back). `nil` / `false, why` for a craft without one or when not charging. `weapon_fire` gives your ion shot's `e.charge` (0..1). WeaponTrigger 7FC397D4. Added 2026-12-12 |
| `player.is_cockpit()` | `true` in cockpit view |
| `player.skin{ model, scale, rotate, offset }` | Draws that model instead of your craft (outside the cockpit view, where the game's own cockpit stays). See [Player skins and RS1 crafts](#player-skins-and-rs1-crafts). `player.skin(nil)` gives your craft back. `true`, or `false` and why |
| `player.is_skinned()` | `true` while a skin is on your craft |
| `mission.stats()` | `{ time, shots, other_shots, hits, accuracy, enemies, kills, friendlies, friendlies_lost, lives_lost, targeting_uses, targeting_seconds, targeting, endurance }`: what the results screen and the medals are made from. `time` in seconds, `accuracy` in percent, `kills` the enemies you destroyed, `enemies` how many appeared. `targeting` = the medal's targeting score (max(0, 100 - 0.5 x uses - 100 x seconds / 60), StatsTargeting 7FC467C0); `endurance` = Endurance's medal count (stats +0x54) (both added in API 2.5) |
| `mission.get_medal_requirements([mission])` | The game's medal table (medalreqs, which MedalRank 7FD765F4 checks the results against) for mission 0..17 (default: the one being played): `{ mission, bronze = {...}, silver = {...}, gold = {...} }`, each `{ time, kills, accuracy, friendlies_lost, lives_lost, targeting }`: `time` = most seconds, `kills` / `accuracy` (%) / `targeting` = least, `friendlies_lost` / `lives_lost` = most; -1 = not checked. Endurance (mission 15) has `endurance` (least) instead of `friendlies_lost`. `nil, why` in a custom level (no argument) or for a bad number. Added API 2.5 (2026-12-12), 🟡 untested |
| `mission.get_medal_progress()` | The medal your stats earn right now, checked the way the results screen does: `{ medal = "gold" / "silver" / "bronze" / nil, mission, time, kills, accuracy, friendlies_lost, endurance, lives_lost, targeting, next, missing }`. `next` = the next better medal (nil at gold), `missing` = the names of what it still needs (`"time"`, `"kills"`, `"accuracy"`, `"friendlies_lost"` or `"endurance"`, `"lives_lost"`, `"targeting"`; time / lives / friendlies already over their limit can't be won back). `nil, why` when not in an original mission. mods\medal_mod shows it live. Added API 2.5 (2026-12-12), 🟡 untested |
| `mission.fail()` | Ends an original mission lost: your last life goes (lives set to 1 and your craft destroyed), so the game shows its own game over. The infinite lives cheat stops it. In a custom level use `level.lose`. `true`, or `false` and why. Added 2026-12-05 for Rogue Elites, 🟡 untested |
| `mission.default_craft()` | The craft id the loaded original mission starts in (`"xwing"`, `"speeder"`, ...), from the game's own table (MissionDefaultCraft? 7FC45F54, done in C++ by the level number; Imperial Academy Heist and Strike at the Core depend on the part). `nil` in custom levels. Added 2026-12-05 for Rogue Elites, 🟡 untested: the level number as the table's index is a guess |
| `mission.timers()` | The mission script's running timers: a list of `{ id, seconds_left }` |
| `wingmen.list()` | Your wingmen: a list of `{ slot, handle, class, health, max, alive, extra }`. `slot` is 1 or 2 (the game's two wingman slots) or 3-9 (extra wingmen, `extra` true: see "More than two wingmen"), `class` an `objects` id, `max` the most health seen |

Events (`events.on`), handed over once a frame before `update`:

| Event | Arguments | When |
|---|---|---|
| `"player_hit"` | `amount`, `health` | Your craft lost health this frame (shots or crashes; the amount after `enemy_damage`) |
| `"player_died"` | `lives` | Your craft started to explode (`lives`: before the game takes one) |
| `"player_respawn"` | none | You fly again after a death |
| `"player_state"` | `new`, `old` | The craft's state changed (`playercraft_state` numbers) |
| `"lives_changed"` | `new`, `old` | The lives counter changed |
| `"wingman_hit"` | `slot`, `amount`, `health`, `class` | A wingman (slot 1 or 2, extras 3-9) lost health this frame |
| `"wingman_died"` | `slot`, `class` | A wingman was destroyed |
| `"object_destroyed"` | `class`, `by_player`, `enemy`, `handle`, `killer`, `kept`, `scripted` | Any object in the level was destroyed: `class` is an `objects` id (`objects.name(class)` gives its name, 0 unknown), `by_player` true when it counts as your kill, `enemy` true when it was on the other side, `handle` its game handle (as `world.info(h).handle`; gone by now unless kept), `killer` the handle of whatever hit it last (-1 unknown; added 2026-12-11), `kept` true when `world.set_keep_on_death` kept it (still there, health 0, for Lua to finish), `scripted` (kept ones) its level record has a death script (API 2.5) |

```lua
events.on("object_destroyed", function(class, by_player, enemy)
    if by_player and class == enemy_ships.TIE_FIGHTER then log("TIE down") end
end)
events.on("player_hit", function(amount, hp)
    local _, max = player.get_health()
    if hp < max * 0.25 then sfx.play(sfx.MOVE) end   -- low health beep
end)
```


### Objects in combat: world.damage, invulnerable, health, speed, object_hit, weapon_fire

Added 2026-12-11 (API 2.0 phase 2, thread "Plan the modding API 2.0"): damage, invulnerable and both events ✅ tested 2026-12-11; health and speed (batch 2) 🟡 untested. Code: `src/runtime/lua_player.cpp`,
the ObjectDamage hook in `debug_overlay.cpp`, the bolt hooks in `world_spawn.cpp` (AI) and `hle_game.cpp` (yours).
Handles: a `world.spawn` handle, a game handle (`world.info(h).handle`, the events' handles) or an object.

| Function / event | What it does |
|---|---|
| `world.damage(h, amount [, attacker [, kind]])` | The object takes a hit of `amount` at the next frame, as from a shot (ObjectDamageByHandle? 7FCDD6B4: its class's own Damage runs, so it sparks, dies its own way, and the kill counts for `attacker`). Works on your craft too. `kind` `"ion"` (API 2.0 G14): an ion hit (hit type 2) that drains its ion meter, not health, and stuns it when the meter runs out (`attacker` may be `nil`). `"shatter"` (2026-12-22): a TIE throws its wreck pieces out first, every time (its own death only sometimes does); give an amount that kills. `true`, or `false` and why |
| `world.get_ion(h)` / `world.set_ion(h, points)` | Ion meter points left and stun seconds left (0: not stunned) / sets the meter (0 or more). A flight group (FLY's stand-in for a placed fighter) means its first fighter, here and in `set_stunned` / `is_stunned` / an ion `world.damage`. AI objects only (`nil, why` / `false, why` for your craft). Every AI object has one: the level record's size (0 without a record: its first ion hit stuns it 0.25 s, then 150). An ion hit drains it; at 0 the object is **stunned** for the record's stun time (0 there = for good: the "disable the ship" goals): no gun fires and its AI waits, but it keeps to its path; ion sparks, the record's "disabled" script; when the time runs out the meter refills and the "recovered" script runs (ObjectDamage? 7FCDCD14, OBJsimpleAI+::WeaponsUpdate? 7FCDCAA0; API 2.0 G14, 2026-12-11, unbuilt) |
| `world.set_stunned(h, seconds)` / `world.is_stunned(h)` | Stuns it now for `seconds` (`"forever"`: for good; `0` ends a stun, and it recovers the game's way on its next update: the "recovered" script runs). No sparks or "disabled" script (those come from an ion hit: `world.damage(h, n, nil, "ion")`) / whether it is stunned |
| (path riders and ion) | An object riding a path (`path.follow`) that an ion stun hits leaves the path and drifts on from where it was hit (as the game's AI-flown ships do, e.g. the Maw's shuttles), slowing a little; when the stun ends it flies back (turning toward its place on the path, a little faster than the path's speed) and rides on. Asleep riders (`path.follow`'s default hold) have their stun counted down by the path code; their record's "recovered" script does not run. Not for a flight group's leader (its fighters are the ones hit). In custom levels a stunned AI ship that is on no path drifts straight on along its nose too (its mover kept turning toward a stale goal: Home One spun in place); original levels keep the game's own way (ai_brain.cpp hle_AiMoveStep) (2026-12-12, unbuilt) |
| `world.set_invulnerable(h [, on = true])`, `world.is_invulnerable(h)` | No hit lowers its health (the game's ObjectDamage gets amount 0). Your craft and Star Destroyers don't go through ObjectDamage (use the `invincible` cheat; SDs are never hurt). Lasts until it dies, the mission ends or Lua reloads |
| `world.set_min_health(h, hp \| nil)`, `world.get_min_health(h)` | (2026-12-19) A health floor: no hit takes it below `hp` (ObjectDamage gets a smaller amount; its health is put back up after), so hits never kill it. `nil` / 0 clears; `get` gives the floor or `nil`. A scripted kill (amount 1000000+, `world.destroy`) still kills. Classes that never call ObjectDamage are not changed. The objective cards' MUST SURVIVE holds its targets at 10 (half their health if that is less) and fails the mission when one gets there, the object still alive for the fail cutscene. Lasts until it dies, the mission ends or Lua reloads |
| `events.on("object_hit", function(e))` | An object other than your craft lost health (or was hit while invulnerable): `e.handle`, `e.attacker` (-1 none), `e.amount` (health lost), `e.health` (now), `e.type` (the hit's type, hit +0x0C: 1 = a laser bolt, 0 with `e.attacker` -1 = no shooter, such as a crash; tested 2026-12-11), `e.class`, `e.by_player`. An ion hit (`e.type` 2) has `e.ion` true, `e.ion_left` (meter points left) and `e.stunned` (true on the hit that stunned it; its `e.amount` is 0: ion takes no health). Your craft's hits are `player_hit` |
| `events.on("object_shot", function(e))` | Where a shot struck an object: point, the face normal, type, attacker (2026-12-20, see [Scorch marks](#scorch-marks-on-ships-fxscorch)). Star Destroyers too |
| `world.get_health(h)` / `world.set_health(h, hp)` | Health now (AI objects: obj+0xE4; your craft: +0x6F4) / sets it (above 0, at most 1000000; to kill, `world.damage` or `world.destroy`, so it dies its own way). `nil, why` / `false, why` without the object. Works on your craft too |
| `world.get_max_health(h)` | Full health. Your craft: its config's (as `player.get_health`'s second value). AI objects: the game keeps none, so it is the most health it had since it was made (its level record or class file, the cheats; a fallen AT-AT starts over at its `FallenHealth`), raised by `world.set_health` above it. AI wingmen: the full health the game keeps for them (it calls a wingman damaged below half of it), which `world.set_health` and `stats.set_object(h, "Health", n)` above it raise too (API 2.0 G13) |
| `world.get_speed(h)` | World units a second (AI objects: obj+0xC0, the speed AiSetSpeed? eases; your craft: as `player.get_speed`). Buildings and props: 0 |
| `world.get_velocity(h)` | `x, y, z`: world units a second (obj+0xB4, AiApplyVelocity?: its nose times its speed). `nil, why` without the object |
| `world.set_speed_scale(h, k)` / `world.get_speed_scale(h)` | An AI object's movement runs `k` times as fast (0.1 to 10, 1 = normal): it flies, turns and speeds up `k` times as fast, so its turns keep their size. AiMoveStep? 7FCE54F8 (`ai_brain.cpp`) runs its step with the frame time x `k`. `world.get_speed` still reads its own (unscaled) speed. A flight group's handle (the play test's one-ship groups too) scales the whole group (OBJflock::Update runs with the frame time x `k`); a `path.follow` rider rides `k` times as fast. Not your craft. Lasts until it dies, the mission ends or Lua reloads. `true`, or `false` and why (API 2.0 phase 2 G8, 2026-12-11, unbuilt) |
| `world.set_weapons_on(h, on [, kind])` / `world.is_weapons_on(h [, kind])` | An AI object stops firing (`false`) or fires again (`true`). `kind`: `"laser"`, `"ion"`, `"missile"` or `"bomb"` (none = all). Every shot of that kind is stopped, the game's own AI's and `weapon.launch`'s (no bolt and no muzzle flash; its fire sound still plays); Lua's own `weapon.fire` / `weapon.auto` shots still go (API 2.5: this replaced `weapon.set_ai_fire`; the AI brains' `ctx.game_fire(false)` uses it for laser + ion and turns them back on when the brain stops). A flight group's handle sets its members too. Not your craft (`player.set_ammo`). Lasts until it dies, the mission ends or Lua reloads. `set`: `true`, or `false` and why; `is`: `true` when that kind (no kind: every kind) can fire. The game's AI has no ammo (its fire code counts nothing), so ammo is a script: count `weapon_fire` for `e.handle` and switch the weapon off at the limit. Hooks: AiLaserBoltFire, AiIonBoltFire?, HomingMissileLaunch, BombDrop (none of their callers read the return). Added 2026-12-12, unbuilt |
| `events.on("weapon_fire", function(e))` | A laser bolt was fired: `e.handle` (the shooter), `e.player` (yours), `e.x`, `e.y`, `e.z` (an AI gun's muzzle; your craft's position for yours; a missile's launch point), `e.weapon` (`"laser"`, `"missile"` for homing missiles: TIE fighters' and your A-wing / Falcon's, or `"bomb"` for an AI's bombs: TIE bombers, or `"ion"` for ion bolts: Star Destroyer and Hoth ion cannons, the Y-wing / B-wing / T-16 charged ion shot (yours with `e.charge`, 0..1); 2026-12-11 unbuilt). Not torpedoes or bombs yet. Many a frame in a battle: keep the handler short |

Nothing is queued for `object_hit` / `weapon_fire` until a mod listens to it. Up to 512 of each a frame.

```lua
events.on("object_hit", function(e)
    if e.by_player and e.health <= 0 then log("finished off " .. objects.name(e.class)) end
end)
world.spawn { class = enemy_ships.TIE_FIGHTER, x = 0, y = 200, z = 500, done = function(h)
    if not h then return end
    world.set_invulnerable(h)            -- a boss that can't be hurt until ...
    timer.after(30, function() world.set_invulnerable(h, false); world.damage(h, 50) end)
end }
```

Not readable yet: a score (the game has none while flying; ranks come from medals), the medals a
mission needs, the objective. Besides `player.set_lives`, `player.set_health`, `player.set_ammo` and `mission.fail`, mods can't change these values; the
cheats (`invincible`, `infinite_lives`, `infinite_ammo`) cover the common wishes. The `rogue_elites` mod (hardcore
mode: one life, tougher enemies, stock craft, a lost wingman fails) uses them: `API\research\rogue-elites\ROGUE-ELITES.md`.

### Player ion stun: player.set_ion_stun, get_ion, set_stunned, player_ion

Added API 2.5 (2026-12-12), ✅ confirmed in game. In the game an ion shot (Star Destroyer ion cannons, hit type 2) drains an
AI craft's ion meter and stuns it, but only takes health off yours (PLAYERcraft*::Damage 7FC3BD50 ignores the type).
`player.set_ion_stun(true)` gives your craft an ion meter: ion hits drain it instead of health, and an empty meter stuns
you. Stunned, your controls are dead but the craft keeps its momentum, like in real space: the turn, bank and speed you had stay, then ease over 2 s into a slow drift at one gentle angle (START still pauses), the game's blue ion
sparks play on your craft, and after it the meter is full again. By default (2026-12-16) on in custom levels (the level reads 99, `cmission::running`) and off in the original levels
(the game's own way); a mod's `set_ion_stun(true / false)` wins in both. Back to that default when the mods reload
(player_ion.cpp, hooked through hle_PlayerCraftDamage). `get_ion_stun().on` says whether it is on now.

| Function | What it does |
|---|---|
| `player.set_ion_stun(on [, {points, time, recharge, health, drift}])` | Turns it on or off. `points` (40): ion damage before a stun (an SD ion cannon bolt does 10). `time` (3): seconds stunned. `recharge` (10): points a second the meter refills after 2 s without an ion hit. `health` (`false`): `true` = ion hits also take health, as the game does. `drift` (0.15): 0 - 1, how fast the craft turns in the slow drift it eases into (0: it ends up flying straight; no tumbling, 2026-12-12). `true`, or `false` and why |
| `player.get_ion_stun()` | `{ on, points, time, recharge, health, drift }` |
| `player.get_ion()` / `player.set_ion(n)` | The meter left and its full value (`nil, why` outside a mission) / sets it (at most full) |
| `player.set_stunned(seconds)` / `player.is_stunned()` | Stuns your craft now (works with ion stun off too; 0 ends a stun) / `true` and the seconds left, or `false` |
| `player.get_handle()` | Your craft's handle (for `world.damage`, `world.info`, ...), `nil` outside a mission |
| `player.get_weapon_ammo()` | `primary, secondary`: the counts of your craft's own launchers (a LockOn primary, an own secondary: see Hardpoints in Object stats), `-1` unlimited, `nil` when that weapon is the game's (its HUD shows that one). Added 2026-12-15, the TIE bomber |
| event `player_ion` | `function(e)`: an ion hit on your craft while ion stun is on: `e.amount`, `e.ion_left`, `e.stunned` (this hit stunned you), `e.attacker` (handle, -1 none) |

```lua
player.set_ion_stun(true, { points = 30, time = 4 })
events.on("player_ion", function(e)
    if e.stunned then hud.toast("ION HIT: SYSTEMS DOWN") end
end)
```

### Hold-B charged shot: player.set_charged_shot, charge events

Added 2026-12-20 (thread "Make the hold-B ion shot hookable"), 🟡 untested, unbuilt (CMake re-run + FULL rebuild). Every
craft's secondary (B) goes through the game's WeaponTrigger 7FC397D4, now hooked (charged_shot.cpp): a tap fires the
secondary as before; holding it past `ChargeStart` (0.3 s) charges, with a hum that rises in pitch; letting go at a full
charge fires the charged shot (an early release fires nothing, the game's rule; `ChargeNeedsFull: false` fires at any
charge). Which shot is the craft file's `"ChargedShot"` (Object stats, OBJECT-JSON section 18) or this session's
`player.set_charged_shot`:

| Mode | What a hold does |
|---|---|
| `"native"` | The Y-wing, B-wing and T-16 fire their own ion cannon (the default for them). On any other craft it means `"ion"` |
| `"ion"` | Any craft: a generic charged ion shot (blue ion bolts, `ChargeBolts` side by side at the nose or from its `SecondaryHardpoints`, aimed like the game's, size / speed / damage between the `Charge*Min` and `Charge*Max` values by the charge). The ion crafts keep their own cannon |
| `"none"` | No charging: a hold is a tap (the default for crafts without an ion cannon) |
| `"lua"` | It charges and hums, nothing fires: your mod does the shot on `charge_release` (for example the B-wing focus cannon beam on hold-B) |

| Function / event | What it does |
|---|---|
| `player.set_charged_shot(mode [, hum])` | Sets the mode for your craft over its file's, until Lua reloads; `nil` = the file's again. `hum` (true): `false` = no charge hum (play your own). `true`, or `false, why` for an unknown mode |
| `player.get_charged_shot()` | The mode in use for your craft now (`"native"`, `"ion"`, `"none"`, `"lua"`), `nil` without a craft |
| event `charge_start` | `function(e)`: charging began: `e.charge` (0), `e.time`, `e.full`, `e.mode` |
| event `charge` | Every charging frame: `e.charge` (0..1), `e.time` (seconds charged), `e.full`, `e.mode` |
| event `charge_release` | The button let go after charging: `e.charge`, `e.time`, `e.full`, `e.mode`, `e.fired` (the game or our ion shot fired) |

The events come a frame late (they are queued on the game thread), so a handler can't stop a native shot: to replace it
set the mode to `"lua"` first. Not covered: the homing lock-on secondaries (they don't use WeaponTrigger). The generic hum
uses the Y-wing's sounds 0x38 / 0x39 (`ChargeSound`, `ChargeFireSound` change them).

```lua
player.set_charged_shot("lua")
events.on("charge", function(e) hud.toast(string.format("CHARGE %d%%", e.charge * 100)) end)
events.on("charge_release", function(e)
    if e.full then fx.blast{ x = 0, y = 0, z = 0 } end  -- your own shot here
end)
```

### Crashes and collisions: player_collide, object_crash

Added API 2.5 (2026-12-12), ✅ confirmed in game. Two events, from the game's own collision code (collide_events.cpp, hooked
through PLAYERcraft::Collide? 7FC3C35C and AiMoveCollide? 7FCE3E0C; the game's response runs as before).

| Event | When, and what `e` holds |
|---|---|
| `player_collide` | Your craft hit something: the ground, water, a building or another world shape, or an object (a ship, a walker, a probe droid...). `e.surface` = `"ground"`, `"water"`, `"object"` or `"world"` (another world shape, such as the Maw's), `e.object` = the object's handle (surface `"object"` only), `e.x, e.y, e.z` the point, `e.nx, e.ny, e.nz` the surface's normal, `e.damage` the health your craft lost (0: a scrape that did nothing), `e.hard` the game's hard-crash path. Scraping along the ground can send one every frame |
| `object_crash` | An AI craft's move ran into the ground or an object and hurt it (a TIE flying into a hill): `e.handle`, `e.class`, `e.x, e.y, e.z` where it was, `e.damage` the health it lost, `e.destroyed` (it went down with it). Not walkers, turrets or capital ships (they don't move that way) |

```lua
events.on("player_collide", function(e)
    if e.surface == "ground" and e.damage > 0 then hud.toast("HULL DAMAGE: " .. math.floor(e.damage)) end
end)
events.on("object_crash", function(e)
    if e.destroyed then log("a " .. e.class .. " crashed") end
end)
```

### Original mission script: parts and flags

Added API 2.5 (2026-12-12), 🟡 not tried in game yet. Original missions only (nil / false and `"not in an original
mission"` in custom levels, menus and cutscenes with no craft). Code: `lua_player.cpp` (`scriptFrame`), names and parts
from `debug_overlay.cpp`.

An original mission's script moves through **parts** (1, 2, 3 ... per mission, the same numbers the debug overlay shows)
and turns **flags** on and off (128 per mission, 0 to 127, written `2B` in hex in the log and in `events.txt`). Names
come from `debug\events.txt` (no rebuild, read at start):

```
seq l03 part 2 = Escort the transports
seq l03 flag 2B = AT-STs
```

An unnamed part or flag still works by number; its `name` is just nil.

| Call / event | What it does |
|---|---|
| `mission.get_part()` | `part, name`: the part now (`name` nil if unnamed). `nil, why` outside an original mission |
| `mission.get_flag(f)` | `on, name`. `f` = a number 0..127 (`0x2B` for flag 2B) or the flag's name from events.txt (this mission's) |
| `mission.set_flag(f, on = true)` | Turns a flag on or off: the mission's triggers react as if their own script did it (skip a stage, hold one back). `true`, or `false, why` |
| `mission.get_flags()` | `{ {flag = n, name = ...}, ... }`: the flags on now |
| `events.on("mission_part", fn(e))` | The script moved to a new part: `e.part`, `e.old`, `e.level` (`"l03"`), `e.name` |
| `events.on("mission_flag", fn(e))` | A flag changed: `e.flag`, `e.on`, `e.level`, `e.name`. What a mission starts with is not sent (read `get_flags`) |

```lua
events.on("mission_flag", function(e)
    if e.on and e.name == "AT-STs" then hud.toast("Walkers incoming!") end
end)
```

**Naming them: `mods\story_logger`.** Play an original mission with it on: each part change and flag change goes to
the log as a `STORY` line with the mission time, the voice line heard just before, and the events.txt line to fill in
(`<- unnamed: seq l03 flag 2B = ?`), plus a short note on screen. Search the log for `STORY`, put names in
`debug\events.txt`.

### Player skins and RS1 crafts

Added 2026-12-08 (thread "RS1 craft swap mod"), 🟡 not tried in game yet. Code: `src/runtime/rs1_import.cpp`,
`src/runtime/weapon_models.cpp` (`attachPlayer`), the draw skip in `hle_game.cpp` `chain::craftDraw` (under upstream's `hle_CraftDraw`, coop.cpp). Sample mod:
`mods\rs1_crafts`. Notes: `API\research\rs1-crafts\RS1-CRAFTS.md`.

```lua
local ok, models = rs1.import()  -- the folder chosen in the launcher's GAME > Game paths
if ok and models[player.craft()] then
    player.skin { model = models[player.craft()], scale = 1, offset = { 0, 0.2, 0 } }
end
```

| Function | What it does |
|---|---|
| `player.skin{ model, scale = 1, rotate = {x, y, z}, offset = {left, up, forward} }` | `model`: a model name as the weapon models use them (`objects\models\<name>.glb`, or one `rs1.import` made). It is drawn at your craft with the craft's own turn, instead of the craft. `rotate` in degrees (x, then y, then z), `offset` in metres along the craft's own axes. Model axes: +Y up, +Z forward (the nose), +X left, 1 unit = 1 m. Not drawn in the cockpit view (the game's craft draw runs there as usual). A swap or a respawn that makes a new craft object drops the skin: put it on again (`craft_swapped`, or check `player.is_skinned()`). `true`, or `false` and why (`"no player craft"`, `"no model ..."`) |
| `player.skin(nil)` | Your own craft again |
| `player.is_skinned()` | `true` while a skin is on the craft you fly now |
| `rs1.import()` | Reads Rogue Squadron 3D (PC, 1998) from the player's own install: the folder chosen in the launcher's GAME > Game paths ([Other games' files](#other-games-files-game-paths-and-needs); since 2026-12-09, it used to take the folder; read only). A mod using it puts `"needs": ["rs1"]` in its mod.json. Makes `.glb` models of the crafts both games share in `<user folder>\imported\rs1\` (once, kept until DATA.DAT changes) and registers them. `true, { [craft id] = model name }`, or `false, why` |
| `rs1.crafts()` | `{ { id = "xwing", model = "rs1_xwing" }, ... }`: the crafts it converts: `xwing`, `ywing`, `awing`, `speeder`, `falcon`, `rudi` (RS1's own models of them, sized to the Rogue Leader craft's length) |

What a skin does not have: the game's engine glows and the craft's shadow (both drawn by the craft's own draw, which
is skipped), and the weather's rain on the hull. Light: the weapon models' fixed ambient 0.45 + sun, no fog. Lasers
still leave from the Rogue Leader craft's gun points. No RS1 data ships with anything: the models are only ever made
on the player's PC from their own install.

---

## Wingman orders and picking

Pick an object under your aim and order your wingmen at it, through the game's own command code.
Code: `src/runtime/wingman_cmd.cpp`; plan: `API\research\ai\WINGMAN-ATTACK-DEFEND.md` (steps 1 and 2: picking,
orders, the lock icon and the d-pad prompt; no radial menu or defend yet). Added 2026-12-01, ✅ confirmed in game (l02 Hoth: AT-STs,
snowtroopers, the Imperial shuttle's cargo container). The
sample mod `mods\wingman_test` uses it: Left Ctrl + G = attack what the aim is on, Left Ctrl + H = form up.
Outside a mission the reads give `nil` and the orders return `false, "not in a mission"`.

Objects are named by their **handle**, the number the game gives each object while it lives (`world.info`
gives `nil` once it is gone).

| Function | What it does |
|---|---|
| `world.pick([opts])` | The object your aim is on, as a handle, or `nil`. The aim is the Mouse aim crosshair while Mouse aim flies the craft, else your craft's nose. The object nearest the aim line in angle wins; enemies count as twice as close. Options: `range` (world units, default 2500), `cone` (degrees off the aim, default 5), `enemies_first` (default `true`), `enemies_only` (default `false`), `crafts_only` (default `false`: only flying crafts), `only_classes` / `skip_classes` (lists of `objects` ids: pick only those / never those). The angle is to the edge of the object's bound sphere (counted up to 40 units), so the aim anywhere on its body picks it. Your craft, your wingmen and destroyed objects are never picked. |
| `world.info(handle)` | `{ handle, name, class, team, enemy, craft, health, down, x, y, z, distance }` or `nil` when it is gone. `down` (2026-12-22): out of the fight, its health at 0 or an AT-AT that has fallen ([AT-ATs](#at-ats)). `name` is names.txt's (`""` unknown), `class` an `objects` id (0 unknown), `team` 1 rebel / 2 imperial (others: neutral), `distance` from your craft (to its origin). `cx, cy, cz, radius`: its bound sphere, the game's own (radius 0 when unknown: then cx..cz is its origin) |
| `world.objects([opts])` | The living objects (health above 0) near a point, nearest first: a list of handles. Options: `x`, `y`, `z` (the point; default your craft; with neither, the whole level), `range` (to the edge of each object's bound sphere; default no limit), `only_classes` / `skip_classes` (lists of `objects` ids), `crafts = false` (leave flying crafts out), `max` (default 64, up to 512). Your own craft is never listed. Added 2026-12-09 for the `rs_damage_fire` mod, unbuilt |
| `world.to_world(handle, ox, oy, oz)` / `world.to_local(handle, x, y, z)` | A point in the object's own axes (right, up, forward from its origin: `fx.emitter`'s `offset`) -> the world now, and back. Three numbers, or `nil` when it is gone. Example: `fx.emitter("damage_fire", { attach = h, offset = { world.to_local(h, x, y, z) } })` puts a fire that rides the ship where a hit landed. Added 2026-12-09, unbuilt |
| `wingmen.attack(handle [, opts])` | Both wingmen attack that object, as the game's "attack my target" does (they chase it with their own attack AI). Returns `true`, or `false` and why: `"no wingmen"`, `"no such target"`, `"not an enemy"`, `"that is one of yours"`. Only enemies, unless `{ any = true }`. `{ voice = true }`: your order line and the wingmen's reply play, the level's own lines for the d-pad attack (WingmanOrderVoice? 7FCD1B2C). The order is given at the next frame, with a toast WINGMEN: ATTACK. When the target is destroyed and a wingman is still attacking, they form up again by themselves. With `{ voice = true }` that form up plays the level's form-up lines too, so the player hears the job is done. The mission's own command script is not told (it reacts only to the d-pad menu). |
| `wingmen.form_up([opts])` | Both wingmen form up on you (the d-pad menu's FORM UP). Returns `true`, or `false` and why. `{ voice = true }`: the level's own form-up order and reply play. |
| `wingmen.set_page(side, { label, classes, not_classes, enemies })` / `wingmen.set_page(side, nil)` | (2026-12-14) A page of the game's d-pad wingman menu, `side` `"right"` or `"left"`: picking it sends both wingmen after every living object of those `classes` (`{ 0x23, ... }`), with the order's voice, as an official mission's TIES / GUNS pages. `label` is the menu's picture: `"ties"`, `"guns"`, `"atst"`, `"atpt"` or `"attack"` (default). It replaces the level's own page on that side; `nil` turns that side off. For this mission (cleared when it ends). `true`, or `false, why`. Official missions fill these pages from their own level records, which spawned objects are not, so a custom mission had only FORM / FLEE. A second pick right after one is ignored by the game's menu. Tested in the background (Defend the Ion Cannon): RIGHT tagged 3 spawned TIEs, LEFT 2 AT-STs. (2026-12-18) `enemies = true`: only the player's enemies (team at +8); `classes` may then be left out (any class); `not_classes = { ... }` leaves those classes out. The level editor's `wingman_orders.lua` uses it in every played custom level: RIGHT = enemy fighters, LEFT = every other enemy (only a side nobody set). Untested |
| `wingmen.get_page(side)` | (2026-12-18) The page `set_page` set on `"right"` / `"left"` this mission: `{ label, classes, not_classes, enemies }`, or `nil`. Untested |
| `wingmen.set_order_voices({ ask, form_up = {order, reply}, right = {...}, leave = {...}, left = {...} })` / `wingmen.set_order_voices(nil)` | (2026-12-18) The voice lines (ids as `voice.play`, 0 none) the d-pad wingman menu plays: `ask` when it opens, then your order and the wingman's reply for FORM UP, RIGHT, LEAVE and LEFT (also `wingmen.attack` / `form_up` with `voice = true`). Official levels set theirs by script (action A27); a custom level has none. Written every frame of this mission (cleared when it ends); `nil` stops writing. Flying for the Empire in a custom level, `wingman_orders.lua` sets the Vader levels' lines (696; 2871/750; 2866/751; 2879/695; 2872/754). A custom level's own lines (level editor LEVEL > ORDER VOICES, 2026-12-23) are level.json `editor_data` `order_voices` (`"ask=2186 form_up=1448/2204 right=1451/2176 leave=1458/2202 left=1455/2199"`, `core.order_voices`): `wingman_orders.lua` sets those instead, for either side. Stock A27's nine values are these voice ids in this order (ask, the four orders, the four replies; its last byte is the menu page, and only page 0, the wingman menu, is covered). `true`, or `false, why`. Untested |
| `wingmen.get_order_voices()` | (2026-12-18) The table `set_order_voices` was given (0 = none), or `nil`. Untested |
| `wingmen.defend(handle [, opts])` | Both wingmen circle that object until it is destroyed (then they form up by themselves), a mod gives another order, or you use the game's own d-pad wingman menu. Options: `radius` (world units; default from the object's size, 200-1500), `height` (above its centre, default 40), `chase` (default `true`: an enemy that comes within `engage` of the object, default max(800, 3 x radius), is chased by both wingmen until it is gone or past `leash`, default 1.6 x engage; then back to the circle), `speed` (default: the wingmen's attack speed, which the wingman tuning mod's speed changes; the object's own speed is added), `any = true` to allow enemies. Returns `true`, or `false` and why. They stay on the game's FORM UP order, so the mission sees formed-up wingmen; the hook on FollowPlayer flies them round the object with the game's own steering. Added 2026-12-01, untested. |
| Multiple orders: `formation` and `size` in `opts` (attack and defend) | `formation = true` sends only the next formation of `size` wingmen (default 2) in slot order (the game's two, then the extras): formation 1 = wingmen 1-2, 2 = 3-4, ... "Next" is the first formation without an order of its own, else the next in turn. `formation = n` sends formation n. Each formation keeps its own target or anchor (a defending one chases attackers on its own); when its target dies it forms up by itself (toast "FIRST FORMATION: FORM UP"). An order without `formation`, `wingmen.form_up()`, the game's d-pad menu and the mission's end end every formation's order. The toast says "SENDING FIRST FORMATION: ATTACK AT-ST". `wingmen.status()` gives each wingman's `formation` (0: none). Added 2026-12-01 , untested. |
| `wingmen.send_away()` | Both wingmen get the game's d-pad "leave" order (WingmenSendAway? 7FCE8750): they fly off for good and the wingman menu stays closed. Returns `true`, or `false` and why. The `hangar` mod uses it. Added 2026-12-01, untested. |
| `wingmen.defending()` | The handle they defend, or `nil` |
| `wingmen.target()` | The handle a mod's attack is on, or `nil` (also `nil` once the player or the mission gives another order) |
| `wingmen.status()` | Every wingman (the game's two and the extras) and what it is doing, for HUD widgets; `nil` outside a mission. `{ alive = 2, total = 2, dismissed = false, wingmen = { { slot, handle, class, alive, health, order, doing }, ... } }`. `doing`: `"attack"` (order 3: an attack, the d-pad attack or a defender's chase), `"defend"` (circling a `wingmen.defend` anchor), `"follow"` (forming up on you), `"leave"` (order 4: the d-pad order that sends them away), `"other"`. `total` counts every wingman this mission has had, so a lost one keeps counting; `dismissed` is `true` once the d-pad "leave" order was given (manager +0x11). Updated once a frame. Added 2026-12-01, untested. |

```lua
input.bind("attack_aim", { key = "Left Ctrl + G", label = "Wingmen: attack my aim" }, function()
    local h = world.pick()
    if h and wingmen.attack(h) then
        log("attacking " .. world.info(h).name)
    end
end)
```

### The lock icon and the d-pad prompt (hud)

Step 2, added 2026-12-01 (untested in game). The proton torpedo's lock look: a red ring with four
arrowheads that slide in onto the object while the lock closes, and a box of d-pad rows beside it. Drawn over
the game in any mouse mode. Only one lock and one prompt at a time (for all mods). The sample mod
`mods\wingman_command` uses it: hold the middle mouse button (V / right stick click) with your aim on an
enemy, then d-pad up = attack, down = form up (or fire / let go to attack, and its sounds: its Mod settings). The icon sits on the centre of the object's bound sphere.

| Function | What it does |
|---|---|
| `hud.lock(handle [, { time = 0.6, color = "red" }])` | The lock icon closes in on that object over `time` game seconds (0: locked at once). `color = "green"` for a friendly lock (defend). Returns `true`, or `false` and why. Locking another object cancels an open prompt. The lock goes by itself when the object is destroyed or the mission ends. |
| `sfx.play(id [, volume [, group]])`, `sfx.stop(group)` | A game sound; see [sfx](#sfx). (API 2.0: was `hud.sound` / `hud.stop_sounds`.) |
| `voice.play_order(id)` | Plays a voice line by its script id (`API\research\sounds\voice-all.txt`), queued as a wingman order line at the next frame. Any level's line works in any level (one voice bank). Example: 248 "Cover us!", 2260 "Copy that." |
| `hud.unlock()` | The icon goes, and an open prompt is cancelled (its `on_cancel` runs). |
| `hud.lock_state()` | `"locking"` or `"locked"`, and the handle; `nil` when nothing is locked. |
| `hud.prompt({ rows, on_select, on_cancel })` | Opens the prompt beside the lock icon (it shows only while something is locked). `rows`: a list of `{ dpad = "up"/"down"/"left"/"right", text = "ATTACK" [, disabled = true] }`, one row per direction, text up to 24 characters (shown in capitals). While it is open the d-pad belongs to the prompt and never reaches the game (so the game's own wingman menu doesn't open under it). A press on a row closes the prompt and runs `on_select(dir)`; a press on a direction without a row, or the lock going, runs `on_cancel()`. A disabled row is greyed and ignores presses. |
| `hud.close_prompt()` | Closes the prompt without running `on_cancel`. |
| `hud.is_prompt_open()` | `true` while a prompt is open. |

```lua
hud.lock(h, { time = 0.6 })
-- ... once hud.lock_state() says "locked":
hud.prompt({
    rows = { { dpad = "up", text = "Attack" }, { dpad = "down", text = "Form up" } },
    on_select = function(dir)
        if dir == "up" then wingmen.attack(h) else wingmen.form_up() end
        hud.unlock()
    end,
    on_cancel = function() hud.unlock() end,
})
```

### Tuning your wingmen (wingmen.set_tuning)

Multipliers for your wingmen (1 = the stock game). The `wingman_tuning` mod sets them from its Mod settings.
They apply to every wingman, in every mission, until changed. RELOAD MODS / Ctrl+R puts them all back to 1.
If several mods set them, the last call wins.

| function | does |
|---|---|
| `wingmen.set_tuning({ ... })` | Sets any of the fields below; the others keep their value. Returns `true`, or `false, why` (a field that isn't a number / boolean). Values are clamped. |
| `wingmen.get_tuning()` | The current values, as the same table. |

| field | range | what it changes |
|---|---|---|
| `speed` | 0.5 - 2.5 | flying speed while attacking (stock 120) and in the game's order 2 (stock 140). Following you is not changed |
| `damage` | 0 - 10 | damage of the wingmen's shots (stock 10 per laser bolt) |
| `toughness` | 0 - 10 | damage the wingmen take from hits (0 = none) |
| `invincible` | true / false | no damage at all, and hits that kill outright do nothing |
| `fire_rate` | 0.25 - 4 | how often their guns fire |
| `accuracy` | 1 - 10 | how far each shot may turn toward the target: 1 = the game's 2 degrees, 10 = 20 degrees |
| `range` | 0.5 - 1.5 | the distance at which their guns start shooting (bolts fade at ~1200 anyway) |

```lua
wingmen.set_tuning({ speed = 1.5, fire_rate = 2, accuracy = 5, invincible = true })
log(wingmen.get_tuning().speed)   -- 1.5
```

### More than two wingmen (wingmen.add)

Up to 7 **extra** wingmen beside the game's two, as an engine feature: any mod or custom level script can call
it. Code: `src/runtime/wingmen_ext.cpp`; how it works: `API\research\wingmen\EXTRA-WINGMEN.md`. Added 2026-12-01,
🟡 not tried in game yet. The sample mod `mods\extra_wingmen` tops you up to its Mod settings' count at each
mission start (default 2 = four wingmen, two each side); Left Ctrl + J adds one, Left Ctrl + L sends the last away; its Formation setting picks V, flock behind or flock in front.

Extras fly in a wider V behind the game's two (one more each side per row), follow you, take the d-pad orders,
`wingmen.attack` / `wingmen.form_up`, the mouse wingman commands and `wingmen.set_tuning` like the game's two. They
are silent (voices stay with the game's two), mission scripts don't know them, a ship swap doesn't change their
craft, and they are not made again after a death or a restart (call `wingmen.add` at `mission_start`). They can
only be a craft the level already has wingmen records for (the level loaded its model).

| Function | What it does |
|---|---|
| `wingmen.add([opts])` | Asks for one more wingman. Returns `true` (it is made at the next frame, once you fly; it waits up to 60 game seconds, for fly-ins), or `false` and why: `"not in a mission"`, `"no room: 7 extra wingmen at most"`, a bad option. Options: `class` (an `objects` id from `objects.XWING` 0x77 to `objects.TIE_FIGHTER_SQUADRON` 0x7C; default: the wingman craft the game gives your craft), `offset = { x, y, z }` (its place in the formation, see `set_offset`), `fill_slots` (default `false`; `true`: when one of the game's two slots is free, the new wingman may take it and becomes a normal wingman), `done = function(handle, why)` (called when it is made with its handle, or with `nil` and why: `"this level has no wingman craft"`, `"the player didn't fly in time"`, `"the mission ended"`, ...) |
| `wingmen.remove(handle)` | An extra leaves (removed from the level). `true`, or `false, "not an extra wingman"`. The game's two can't be removed. |
| `wingmen.extras()` | The extras' handles, a list (slot 3 first) |
| `wingmen.count()` | How many wingmen you have now, the game's two included |
| `wingmen.slot(handle)` | 1 or 2 (the game's two), 3 - 9 (extras), or `nil` |
| `wingmen.get_offset(handle)` | `x, y, z`: where that wingman flies while following you, in your craft's frame (the game's: slot 1 (-18, 0, 52), slot 2 (18, 0, 52) on most levels); `nil` if it isn't a wingman |
| `wingmen.set_formation([name])` | The extras' formation: `"v"` (default: each row a step further back and further out), `"flock_back"` (in line behind each of the game's two, like a flock of birds, the first level with you), `"flock_front"` (in line ahead of each of them). Without a name it gives the current one; with one it sets it (`true`, or `false` and why) and the extras move into it at the next frame. Offsets a mod set itself (`offset`, `set_offset`) are kept. Back to `"v"` on RELOAD MODS / Ctrl+R |
| `wingmen.set_offset(handle, x, y, z)` | Moves that wingman's place in the formation (any wingman, the game's two too, until the game makes it again). Each value within ±2000. `true`, or `false` and why |

`wingmen.list()` now also lists the extras (`slot` 3-9) and every entry has `handle` and `extra` (true for 3-9).
The events `wingman_hit` and `wingman_died` come for extras too, with their slot (3-9).

```lua
events.on("mission_start", function()
    for _ = 1, 2 do                                -- four wingmen, two each side
        wingmen.add({ done = function(h, why)
            if h then log("wingman " .. wingmen.slot(h) .. " joined") else log(why) end
        end })
    end
end)
-- a custom formation: slot 3 high above you
local h = wingmen.extras()[1]
if h then wingmen.set_offset(h, 0, 40, 60) end
```

---

## HUD panels

Added 2026-12-01 (untested in game). A mod's own small box of text and icons on the flight HUD, drawn over the game
while the player flies: hidden while paused, loading or in a cutscene, and while the launcher or F1 menu is open.
Hidden whenever the player's HUD is (see "Mod GUIs follow the HUD"). Every panel goes when the mission ends, on
RELOAD MODS / Ctrl+R, and when its mod fails. The sample mod
`mods\wingman_status` uses it ("WINGMEN 2/2" and a mark per wingman).

Positions are in HUD units: the game's picture is 640 x 448 of them at any window size, so a panel keeps its
place beside the game's own HUD.

| Function | What it does |
|---|---|
| `hud.panel(name, def)` | Opens this mod's panel of that name, or changes it (call it again with new rows; calling only when something changed is cheapest). Up to 8 panels per mod. |
| `hud.close_panel([name])` | That panel goes (no name: every panel of this mod). |
| `hud.is_panel_open(name)` | `true` while this mod has a panel of that name (even while it is hidden). |
| `hud.world_bar(name, { x, y, z, value, color, width, range, label, cutscene })` | Opens or moves this mod's bar of that name: a small health bar floating over the world point `x, y, z`, projected with the flight camera (it stays the same size on screen). `value` 0..1 (default 1) is its fill; `color` as a panel part's (default: green, yellow below 60 %, red below 30 %, as the F3 overlay's bars); `width` in HUD units (default 40, 4..320); `range` hides it farther than that from the camera (0 default: any distance); `label` a short text over it. Hidden behind the camera and with the HUD; up to 32 per mod. Gone when the mission ends or the mods reload. The challenge maps put one over each objective (`world.info(h)`: `cy + radius`). Added 2026-12-13. |
| `hud.close_world_bar([name])` | That bar goes (no name: every bar of this mod). |
| `hud.set_radar([on])` | Hides (`false`) or shows (`true`) the game's radar; returns `true` while it shows (no argument: only asks). Back on when the mods reload. Rogue Elites' no-radar rule; `mods\radar_test` toggles it with Left Ctrl + Left Shift + U. Works through RadarDraw? 7FCD4E34's own skip byte (radar +0x270). |
| `hud.set_cockpit_only([on])` | `true`: the game's whole HUD (radar, health, secondary, ...) shows only in the cockpit view; the outside views draw none of it. Returns the setting (no argument: only asks). Off again when the mods reload. Rogue Elites' "HUD in cockpit only" rule. |
| `hud.toast(text)` | The short message on screen the game's own craft swap and the debug keys show (up to 120 characters; none over a cutscene). Added 2026-12-08 for the `rs1_crafts` mod, 🟡 not tried in game yet. |

`def`:

| Field | What | Default |
|---|---|---|
| `anchor` | `top_left`, `top`, `top_right`, `left`, `center`, `right`, `bottom_left`, `bottom`, `bottom_right`: where in the picture | `top_left` |
| `x`, `y` | HUD units inward from the anchor's edges (for `top` / `center` / `bottom`, `x` moves it sideways from the middle) | 16, 70 |
| `scale` | size, 0.25 - 4 (1: text 10 HUD units high) | 1 |
| `box` | the dark backing | `true` |
| `border` | a thin border in that color | none |
| `cutscene` | `true`: also shown in movie cutscenes (see "Mod GUIs follow the HUD") | `false` |
| `alpha` | 0 - 1 | 1 |
| `align` | `left`, `center` or `right`: the rows inside the box (added 2026-12-01 for subtitles, untested) | rows hug the anchor's side |
| `columns` | `true`: the parts line up in columns across the rows (part 1 of every row in column 1, and so on; each column as wide as its widest part). A row with `span = true` (`{ span = true, "TITLE", ... }`) stays out of the columns. Added 2026-12-12 for the Medal Mod, 🟡 untested (normal rebuild) | `false` |
| `font` | (2026-12-14) `"fonts/x.ttf"`: a font the mod brings, in its own `fonts` folder (`.ttf` / `.otf`, up to 4 a mod, 24 MB each), for letters the app's font lacks (other languages). Baked with Latin and its accents, Greek, Cyrillic and Japanese (kana and the common kanji); other letters show as boxes. Fonts are read once, when the game starts: a font added later needs a restart. An error when it isn't there. | the app's font |
| `rows` | up to 12 rows, each a list of up to 16 parts drawn left to right (a row can also be one text or one part) | (needed) |

A part is text (`"WINGMEN"` or `{ text = "2/2", color = "red", size = 1.2, pulse = true }`) or an icon
(`{ icon = "chevron", color = "green" }`). Icons: `chevron` (a small craft, nose up), `dot`, `ring`, `diamond`,
`cross`, `bar` (with `value` 0 - 1, four icons wide; `length` = icons wide), `laser` (2026-12-20: a small laser-tube
gauge, `value` 0 - 1 its fill, glowing in its colour with a white-hot core, ticks every 10 %, `length` icons wide, default 8). `pulse = true` blinks it gently. In a `columns` panel a part's
`align = "left"` (default), `"center"` or `"right"` places it inside its column (numbers line up on the right). Colors: `"hud"` (the HUD's
pale text, the default), `"white"`, `"red"`, `"green"`, `"orange"`, `"yellow"`, `"blue"`, `"grey"`, `"#RRGGBB"` or
`{ r, g, b [, a] }` (0-255).

```lua
events.on("update", function(dt)
    local st = wingmen.status()
    if not st or st.dismissed then hud.close_panel("wingmen") return end
    local row = { "WINGMEN", { text = st.alive .. "/" .. st.total, color = "white" } }
    for _, w in ipairs(st.wingmen) do
        if w.alive then row[#row + 1] = { icon = "chevron", color = w.doing == "attack" and "red" or "orange" } end
    end
    hud.panel("wingmen", { anchor = "top_left", x = 16, y = 60, rows = { row } })
end)
```

## Mission texts (announcer)

Added 2026-12-12, 🟡 untested (CMake re-run + normal rebuild: new hud_text.cpp). The game's own mission texts,
drawn by the game in its gold font with its fades: the big **centre text** a mission script shows ("READY?",
"BEGIN!" in Endurance) and the **counter line** ("WAVES DESTROYED: 12"). Only in a mission; calls made outside one
are dropped. They hide with the game's HUD by themselves. For the announcer's **voice** use `voice.play(id)` (see
"Voice lines and subtitles"; Endurance: 1880 "Next wave incoming!", 1861 "Ready?", 1862 "Begin!", 1860 "Wave
completed!"), or `voice = id` below. API\research\endurance\ENDURANCE.md has the game's side.

| Function | What it does |
|---|---|
| `hud.announce(text [, secs])` | Shows `text` in the centre for `secs` seconds (default 2, up to 600), fading in and out. A new one pushes the one on screen out (the game keeps two). |
| `hud.announce{ text = ... \| key = ..., secs, size, voice }` | `key`: one of the game's texts, looked up as `InGame/<key>` (`"Endurance/ready"`, `"Endurance/life"`, ...: in the game's language). `size` 0.25 - 4 (own text only; 1 = the game's size). `voice`: a voice line played with it (as `voice.play`). `color` (or `colour`): the text's colour, a name (`"red"`, `"orange"`, `"yellow"`, `"gold"`, `"green"`, `"blue"`, `"white"`, `"grey"`), `"#rrggbb"` or `{r, g, b}`; without it the game's gold (0xFBE351). Written to the text's colour 0 (TextSetColor 7FD3EA00's bytes) after the game's show call, which sets gold on every show (2026-12-13, normal rebuild, untested) |
| `hud.close_announce()` | Fades the centre text out now. |
| `hud.counter(text)` | Shows the counter line (where Endurance's score sits) until it is closed. Call it again with new words to change them (no fade when it is already showing). |
| `hud.counter{ text = ... \| key = ..., counter = n }` | `counter` 0 - 127: every `@` in the words shows the game's mission-script counter n (kept up to date by the game). Without it an own text's `@` is left out; a key's `@` shows counter 0. |
| `hud.close_counter()` | Fades the counter line out. |

Text is UTF-8 (characters the game's font lacks show as boxes). The calls run at the start of the next frame.

```lua
local wave = 0
local function nextWave()
    wave = wave + 1
    hud.announce{ text = "WAVE " .. wave, secs = 2, voice = 1880 }
    hud.counter("WAVES DESTROYED: " .. (wave - 1))
end
events.on("mission_start", nextWave)
-- the game's own (cut) texts by key:
hud.announce{ key = "Endurance/challenge" }   -- CHALLENGE STAGE
```

## Glow masks

Added 2026-12-04 (unbuilt). Spots on a texture that light themselves (Home One's windows, lamps): a glow mask PNG
named after the texture plus `_glow` (`tex1_<w>x<h>[_m]_<hash>[_<palette>]_<fmt>_glow.png`, the name `R2_TEX_DUMP`
gives that texture). The mask's colour is the light the spot gives off, times the gain; its alpha marks the lit spots
and makes them solid even where the texture is see-through (Home One's windows are holes in its hull texture). A mask
with no alpha uses its brightness instead, so a plain black and white mask works too. The light is added after the
lighting, so the spots stay bright on the shadow side; fog still covers them far away. A mod ships masks in its
`assets\glow\` folder (any subfolders), with an optional `glow.json` there:

```json
{ "default_gain": 1.5,
  "tex1_256x256_m_0123456789abcdef_14": { "gain": 2.5, "color": [1.0, 0.9, 0.7] } }
```

Masks in texture packs work the same way. `graphics.json` `"glow_masks": false` turns them all off, `"glow_gain"`
multiplies every gain. Texture names below may be written with or without `_glow` / `.png`.

| Function | What it does |
|---|---|
| `glow.list()` | Array of the texture names that have a mask. |
| `glow.get(texture)` | `{ gain, r, g, b, mask }` as it applies now, or nil (no mask for it). |
| `glow.set(texture, gain [, r, g, b])` | That texture's glow strength (0..8) and tint (0..1) until `glow.reset` or Lua reloads. False when it has no mask. Applies to every model using the texture. |
| `glow.reset([texture])` | Back to `glow.json`'s strength: one texture, or all of them (and the bloom back to `graphics.json`'s). |
| `glow.set_bloom([strength])` | The bloom's strength now (the soft halo round glowing spots). With a value (0..8): that until Lua reloads; a negative one goes back to `graphics.json` `bloom_strength`. 🟡 untested (2026-12-04) |

```lua
-- Home One's windows go dark for a second when it is hit (texture name from R2_TEX_DUMP)
local hull = "tex1_1024x1024_m_d1fd867ab66bfee5_14"
glow.set(hull, 0)
timer.after(1.0, function() glow.reset(hull) end)
```

## Lights

Added 2026-12-04 (unbuilt). A mod's own lights for the lighting engine (custom levels only; graphics.json
`"lighting": true`). They light the ground, ships and buildings per pixel, like the laser bolts and the engine glows,
and the volumetric fog will take them too. A light gives `colour x brightness`, fading to nothing at `radius` from it
((1 - distance / radius) squared), and only on the side of a surface facing it. Positions are world units (as
`world.spawn` and `player.position`). Lights go when Lua reloads (Ctrl+R) or with `light.remove` / `light.clear`; a
light that follows an object goes with the object. At most 128.

| Field | Default | |
|---|---|---|
| `pos` | (needed unless `follow`) | `{ x, y, z }` (or `{ x = , y = , z = }`). With `follow`: along the object's own axes from its middle |
| `colour` (or `color`) | white | `"#rrggbb"` or `{ r, g, b }` (0 to 1) |
| `brightness` | 1 | 0 to 8 |
| `radius` | 200 | how far it reaches (up to 5000) |
| `to` | none | `{ x, y, z }`: makes it a line light (a tube from `pos` to `to`, like a laser bolt); `false` makes it a point again |
| `follow` | none | an object (a `world.spawn` handle, or `camera.get_selected`): the light rides on it; `false` lets go (it stays where `pos` says) |
| `block` | false | true: a hull in the way stops it (worked out from the screen, so only what is on screen blocks). Point lights only |
| `on` | true | false: kept but dark |

| Function | What it does |
|---|---|
| `light.add{ ... }` | A new light. Returns its id, or nil and why. |
| `light.set(id, { ... })` | Changes any of the fields above. True, or false and why. |
| `light.remove(id)` | True when it was there. |
| `light.clear()` | Every `light.add` light goes. |
| `light.get(id)` | `{ id, pos, to, colour, radius, brightness, block, on, follow }`, or nil (removed, or its object went). |
| `light.list()` | Array of the ids. |

```lua
-- a green landing light under the object picked in the free camera, blinking
local lamp = light.add{ follow = camera.get_selected(), pos = { 0, -4, 0 }, colour = "#40ff60", radius = 250, block = true }
local lit = true
timer.every(0.5, function() lit = not lit; light.set(lamp, { on = lit }) end)

-- a red tube along a hangar wall
light.add{ pos = { 100, 20, 0 }, to = { 400, 20, 0 }, colour = "#ff2020", radius = 120, brightness = 1.5 }
```

## Ship lights

Added 2026-12-16 (ported from ModdedAPI, confirmed there; `src\runtime\ship_lights.cpp`; decode and design:
`API\research\ship-lights_working_feature\SHIP-LIGHTS.md`). The game's own model lights (the glow sprites and light
beams of the AT-PT lamps, the tanker strobes, the shuttle and lander lights) on any object, at any point of it, plus a
real cone light (custom levels with the lighting engine).

A `light.add` table with any of `glow`, `blink`, `beam`, `spot` or `ground` makes a **ship light** instead of a
lighting-engine light. Glows, beams and ground lights work in original missions and custom levels; `spot` needs the
lighting engine (custom levels, graphics.json `"lighting": true`). Ids start at 0x01000000; `light.set` /
`light.remove` / `light.get` / `light.clear` take them too. At most 1024; they go when Lua reloads, and with their object.

| Field | What |
|---|---|
| `follow` | object handle (`world.objects` / `world.spawn`) or `"player"` (your craft, through craft swaps). Required. |
| `pos` | `{ x, y, z }` on the object (right, up, forward at its real size), e.g. a Ship Editor node's x, y, z |
| `dir` | `{ x, y, z }` the light's direction on the object (a node's nx, ny, nz); default forward |
| `node` | a model node it rides (1-255; a walker's head: AT-AT 0x93, AT-ST 0x28, AT-PT 0x0A), `"auto"` (the node nearest `pos`) or `false` (the object's own axes, default). Its place on the node is taken from the pose the first time it is drawn (log tag `shiplights`) |
| `node_pos` / `node_dir` | with `node` = a model node: the light's spot / direction in that node's own axes (a Ship Editor node's `px, py, pz` / `pnx, pny, pnz`), used as they are instead of taken from `pos` and the first pose. Added 2026-12-17 (BUGS 2.146) |
| `brightness` | 0..4, default 1 |
| `glow` | `{ colour = "white"/"blue"/"green"/"red"/"yellow" (or `"#rrggbb"` = the nearest), size = 1.5, push = 0 (out along dir), cone = -1 (-1 seen from all round, 0 front half, 0.9 narrow) }` or `false` |
| `blink` | `{ off, fade_in, on, fade_out (seconds), start = "on"/"off"/"random"/seconds }` or `false` (steady) |
| `beam` | `{ length = 8, width = 0.4 }` or `false`. The game draws 32 beams at most. |
| `spot` | `{ range = 250, angle = 25 (half-angle, degrees), brightness = 1, colour = "#ffffff" }`, `true` (those) or `false`: a cone light along `dir` that lights everything in it per pixel (ground, ships, buildings), fading to the cone's edge and with distance (falloff 1 - d / range), and the volumetric fog inside the cone. Your craft's lamps shine in the cockpit view too |
| `ground` | `{ radius = 32, ahead = 0, colour = "#ffffff", pool = false, reach = 80, lift = 4 }` or `false`: the game's own dynamic point light (per vertex, as the AT-PT's lamp on the Maw). `pool = true`: on the ground `ahead` units in front (the lamp's heading, flattened), `lift` over it, fading out as the object climbs to `reach`; else `ahead` along `dir` from the lamp |
| `on` | default true |
| `cockpit` | `"player"` lights only: glows also in the cockpit view (default false) |

| Function | What it does |
|---|---|
| `light.set_on(obj \| "player", on)` | Every ship light on that object on / off (also ones added later). `true`, or `false, why`. The Ship Editor's LIGHTS ON/OFF row, the Ship Lights mod's Insert key |
| `light.is_on(obj \| "player")` | `false` once `set_on` turned them off |
| `light.list(obj \| "player")` | The ship lights on one object (`light.list()`: every light) |
| `light.set_game_lights{ beams = true, beam_reach = 6, beam_min_reach = 150, beam_angle = 18, beam_brightness = 1.5, glows = true, glow_radius = 6, glow_brightness = 0.6 }` | The game's own model lights (Academy searchlights and runway lights, AT-AT / AT-PT lamps, Maw train, tanker blinkers...) as real lights of the lighting engine (custom levels): each queued beam throws a cone (reach = beam length x `beam_reach`, at least `beam_min_reach`), each glow lights round it in its colour (radius = glow size x `glow_radius`, 4-80). Fields left out stay; on by default |
| `light.get_game_lights()` | That table |
| `light.set_game_on(obj, on = true)` | Switches on an object's own model lights that wait for their mission's script (so far the Academy searchlights, OBJacademySearchLight +0x1E0: a custom level never sets their flag). `true`, or `false, why` |
| `light.is_game_on(obj)` | On, or `nil` for an object without such a switch |
| `light.set_game_aim(obj, target, { speed = 90 })` | Points an object's own moving model light (so far the Academy searchlights) at `target`: `"player"`, an object, or `{ x, y, z }`; `false` / `nil` lets it sweep again from where it is. `speed` in degrees a second. It first learns which way its head turns from a few seconds of its own sweep (log `[shiplights] searchlight ... aim learned`); until then it sweeps. `true`, or `false, why` |
| `light.get_game_aim(obj)` | `{ learned, failed, aiming, samples }`, or `nil` (not a searchlight) |
| `light.set_model_lights(obj, on = true)` | An object's own model lights (lamps, blinkers, searchlight beam, and the light they cast) on / off. In a custom level they are OFF until switched on, here or for the whole level (`light.set_level_lights`; the level editor's right-click > EXTRAS > LIGHTS, object script `extras`); original missions keep theirs. Your own craft's go by `light.is_on("player")`. AT-AT and AT-PT lamps too (their Update runs them only in their own original mission; in a custom level ship_lights.cpp runs them after it). `true`, or `false, why` |
| `light.set_level_lights(on = true)` | The whole custom level's lights (2026-12-16): every object's own model lights as if each had `set_model_lights`, and the Academy searchlights switched on (`set_game_on`). Off at every level load (original missions: never on, they keep the game's own). Mods that add lights follow it: the Ship Lights mod lights ships and your craft only while it is on. The level editor's WORLD > LIGHTING > LEVEL LIGHTS saves it (level.json `editor_data` `"level_lights": "on"`, put back at each load by `leveleditor\scripts\extras.lua`) |
| `light.is_level_lights()` | On / off |
| `light.get_model_lights(obj)` | `on, has` (`has`: its kind has model lights at all: Academy pieces, searchlight, radar, platforms, AT-AT, AT-PT, Imperial shuttle, landers, tanker, Maw base / train / shield generator, Bespin gas platform, turbolaser turret), or `nil` |
| `fx.set_object_fx(obj, on = true)` | The fires an object keeps burning by itself, undamaged (so far the Bespin balloon engine's 3 exhausts and the Maw refinery top's flare), on / off. In a custom level they are OFF until switched on (EXTRAS > FX, object script `extras`); original missions keep theirs. Damage fires and smoke are not affected. `true`, or `false, why` |
| `fx.get_object_fx(obj)` | `on, has`, or `nil` |

Renamed when ported (API 2 naming): `light.aim_game` -> `light.set_game_aim`, `light.game_aim_info` ->
`light.get_game_aim`, `light.model_lights` -> `light.get_model_lights`, `fx.object_fx` -> `fx.get_object_fx`.

Used by `mods\ship_lights` (every Ship Editor LIGHT node becomes a ship light where `light.is_level_lights()`; your craft's
lights follow it too, `light.set_on("player", ...)`, and Insert = your craft's lights on / off by hand anywhere, until the
next mission),
the Ship Editor's LIGHT / COLOUR buttons and LIGHTS ON/OFF row, and the level editor's EXTRAS > LIGHTS / FX
(`leveleditor\scripts\extras.lua`) and TRACK PLAYER (`leveleditor\scripts\track_player.lua`).

```lua
-- a red blinking light on the tail of the object picked in the free camera, and a white headlamp cone on your craft
local h = camera.get_selected()
light.add{ follow = h, pos = { 0, 3, -12 }, glow = { colour = "red", size = 2 }, blink = { off = 0.8, on = 0.1, start = "random" } }
light.add{ follow = "player", pos = { 0, -1, 6 }, glow = { size = 1.5 }, beam = { length = 10, width = 0.5 },
           spot = { range = 300, angle = 22, brightness = 1.5 } }
```

## AT-ATs

Added 2026-12-13 (lua_atat.cpp; FULL rebuild: hooks OBJatat::Damage 7FD1258C and AtatFallStart? 7FD1277C; 2026-12-14 also OBJatat::Update 7FD14230). The
functions are `world.atat_fall`, `world.atat_explode` and `world.get_atat_state` (above), the class file keys `StandingDamage`, `FallStyle`,
`FallenHitParts` (objects, `ground_atat`). Decode: `API\research\atat\ATAT-FALL.md`. A fallen AT-AT's head is laid level with the
ground as it falls (2026-12-15, `API\research\atat\ATAT-HEAD-FALL.md`): nothing to call.

**A fallen AT-AT is down** (2026-12-22, BUGS-AND-FIXES 2.222). The original missions count an AT-AT when it falls: its fall
script adds to the stage's counter. It still keeps the game's fallen health (200, `FallenHealth`) until its head is shot.
So the moment it falls:
- `world.info(h).down` is `true`;
- the level editor's objective cards count it as destroyed (DESTROY, DESTROY ALL, PROTECT, MUST SURVIVE, and DESTROY
  COUNT, once, at the fall);
- the mission graph's ON DEATH / ON ALL DESTROYED (and every ON DAMAGE) timelines on it start.

One riding a path (`path.follow`, an editor path) stops riding it when it falls; before, the ride carried the fallen
body on until it was destroyed. A spawned AT-AT has no script id, so the game always picked the "up" fall for it;
`FallStyle = "random"` (the default) now picks one of the three, as for the levels' own. The tow cable works on
spawned and placed AT-ATs and plays its own wrap sequence; nothing else follows a fall unless the mission graph or a
card says so.

| Event | When |
|---|---|
| `events.on("route_event", fn(e))` | An object riding a route passed one of the route's events (2026-12-15): `e = { handle, route, event, kind, distance }`. `event` is the event record's number, `kind` `"script"` (the mission's script runs: the Maw train's stops), `"speed"`, `"walker"` (an AT-ST / AT-AT / AT-PT action), `"turn"` or `"other"`. Sent for every rider and every event, also ones whose mission flag kept them from running. |
| `events.on("atat_fell", fn(e))` | An AT-AT has started to fall. `e = { handle, style = "up" \| "collapse" \| "side", cause = "tow" \| "damage" \| "lua" }` (`damage`: `StandingDamage` took it to 0). Its death later is the usual `object_destroyed`. |
| `events.on("atat_down", fn(e))` | (2026-12-14) A fallen AT-AT's fall clip has finished: from now on it can be hurt (the head, or anywhere with `FallenHitParts = "any"`) and `world.atat_explode` works. `e = { handle }`. Not for one that died before its clip ended. |

```lua
-- AT-ATs that fall when shot enough, always sideways, and die from a hit anywhere once down
stats.set("ground_atat", { StandingDamage = true, FallStyle = "side", FallenHitParts = "any" })
events.on("atat_fell", function(e) hud.toast("AT-AT down (" .. e.cause .. ")") end)
-- or: blow each one up 3 s after it lands
events.on("atat_down", function(e) timer.after(3, function() world.atat_explode(e.handle) end) end)
```

## Shields (placeable Maw-style shields)

Added 2026-12-17 (thread "Add placeable Maw-style shields"), ported to api 2026-12-17: built, tested in the Test Range and confirmed in game (BUGS-AND-FIXES 2.133).
Our own see-through energy shields, drawn by us every world pass (no game object, no model file): a **dome** (the upper
half of an ellipsoid standing on its spot: `radius` across, `height` up) or a **plane** (an upright wall standing on its
spot: `width` across, `wall_height` up, turned `turn` degrees from its object's facing, or from +z). Colour at an opacity,
brighter at the edges seen side on and where it meets the ground / a wall's border, a hex pattern drifting over it.
Depth tested, not written (what is inside / behind still shows), both sides drawn. Originals and custom levels alike.

`solid` (default `true`): every collision test that asks for the world shapes (crafts, laser bolts, bombs, missiles, AI
sight) hits it as ground (written as a terrain hit, surface 3, in `hle_CollisionSweep`): crafts crash, shots spark, AI
can't see through. A dome only stops what comes from outside (shots fired inside it go out); a wall stops both ways.
A shield riding an object (`on`) follows it; when that object is gone it flickers out over 0.6 s by itself. 64 at most.
A Lua reload drops them all.

| Call | What it does |
|---|---|
| `world.add_shield{ shape, on \| x, y, z, lift, radius, height, width, wall_height, turn, color, opacity, glow, shimmer, solid, hidden }` | A new shield: its id, or `nil, why`. `shape` `"dome"` (default) / `"plane"`; `on` = a handle it rides (else it stands at `x, y, z`); `lift` units over that spot; `radius` 300, `height` 200 (dome); `width` 400, `wall_height` 200, `turn` 0 (plane); `color` `"#rrggbb"` or `{ r, g, b }` 0-255 (default `"#5ab4ff"`); `opacity` 0-1 (0.35); `glow` 0-1 (0.6: the edges' extra brightness); `shimmer` 0-3 (1: the pattern's drift and pulse speed); `solid` (true); `hidden` (false); `style` `"hex"` (default: drifting hex pattern, edge glow) / `"rs1"` (Rogue Squadron 1's own shield, as its Shield.c does it, see `API\research\maw-shield\RS1-SHIELD.md`: a 20 x 5 faceted dome (a wall: 12 x 6) that is clear except for up to 4 glowing waves: a lasting blue band running up and down every 2 s, a white -> blue / teal / lavender wave sweeping round it every 1-2 s, hit flashes; `opacity` 0.5 = the original's alpha; `shimmer` = wave speed; removed with seconds: RS1's own fall (a bright band from the top over it in 2 s, then fading 1 s), whatever the seconds); `cycle` (true: RS1's colours; false: the waves use `color`); `smooth` (true: rs1 waves on a fine round shell, 32 x 128, soft-edged, their colours mixed by alpha so they blend smoothly; false: RS1's own 20 x 5 facets, colours added as RS1 does) |
| `world.set_shield(id, { the same fields })` | Changes any of them: `true`, or `false, why` |
| `world.remove_shield(id [, seconds])` | Gone at once, or flickers out over `seconds` (then gone). `true` / `false` (no such shield) |
| `world.shield_hit(id, x, y, z [, "red" \| "green"])` | `"rs1"` style only: a hit flash at world point x, y, z: a small soft glow on the shell (red, or green, round a white middle; 0.6 s; about 6% of the shield's size, 14-40 units; up to 16 at once. RS1 itself used one of its 4 waves: a big blocky patch). `true`, or `false` (no such shield, another style, going down). Added 2026-12-17. Real shots call it by themselves: `leveleditor\scripts\shield.lua` listens to `"bolt_end"` (`how` `"hit"`) and flashes any solid RS1 shield whose shell the bolt ended on (green from team 2 / Imperial shooters, else red) |
| `world.get_shield(id)` | Its fields (as add_shield's, plus `id`, `fading`), or `nil` |
| `world.shields()` | Every shield: a list of those tables |

The level editor's **SET AS SHIELD** (right-click any placed object > ACTION SCRIPTS > SET AS SHIELD; a power generator
makes a good projector) puts the object script `shield` on the object and opens the SHIELD panel
(`leveleditor\level_editor\shield.lua`): SHAPE DOME / FLAT PLANE, RADIUS + HEIGHT (dome) or WIDTH + HEIGHT + TURN (plane),
LIFT, COLOUR, OPACITY, EDGE GLOW, SHIMMER, SOLID, PICK LINK (the next object clicked) / CLEAR LINK, REMOVE SHIELD. Saved with
the object (level.json `"scripts"`: `{ name = "shield", shape, radius, height, width, wall_height, turn, lift, color,
opacity, glow, shimmer (percent), solid, link = placed id or 0 }`). `leveleditor\scripts\shield.lua` makes it (level edit
too) and, in play, takes it down (flickering out over 1.2 s) when its LINK or its own object is destroyed; STOP puts it back.

## Hyperspace exit

Added 2026-12-15 (built in api the same day, ported from ModdedAPI). Dropping out of hyperspace, after
The reference clip: a white flash; the screen full of long star streaks pointing out of the middle (where you are
heading) that shrink to dots and fade; the camera's FOV starting wide and easing back (`camera.fov_kick`); the edges of
the picture smeared toward the middle (a zoom blur, the middle sharp) and clearing as the streaks shrink; your craft
carried forward fast, slowing to normal, with the chase camera (so the craft stays put on the screen). Any level, best in
space. The streaks are drawn behind every model (ships and planets hide them); the blur and the flash are over the world
but under the cockpit and the HUD. It runs on the camera's clock, so it waits while the game is paused; it stops when the
mission changes or Lua reloads. Engine: gfx/hyperspace.cpp (hle_SprayParticlesDraw marker 0x5C53C0, camera_rig.cpp
onCameraUpdate for the push and the FOV).

The tunnel (added 2026-12-15, `tunnel` > 0): first the hyperspace tunnel as in the reference clips: a deep navy sky with wide
soft white beams rushing outward from a flickering white core in the middle (redone 2026-12-18 after the 2nd reference clip, the "tunnel speed effect"), going paler near the end into a white-out that becomes the exit's flash. During the exit the chase camera is held where it sat on your craft (it no longer lags far behind the arrival), then handed back to the game over 0.4 s. Your craft
is held where it was meanwhile. Everything farther than `keep` from the camera is covered (your craft stays in front).

The FOV (changed 2026-12-15: the real FOV stretched the ship and the cockpit): by default the camera keeps its
own FOV and only the picture beyond `keep` is squeezed toward the middle as a wider FOV would show it; your craft and
the cockpit (drawn after the effect) keep their look. Where the squeeze needs picture from past the screen's edge, the
edge is smeared outward and darkened (the streaks and the blur cover most of it). `fov_real = true` gives the old real
camera FOV kick.

| Function | What it does |
|---|---|
| `fx.hyperspace_exit([opts])` | Starts the exit now (a running one starts over). `true`, or `false, why` (not in a mission). |
| `fx.hyperspace_stop()` | Ends it at once; the FOV goes straight back. |
| `fx.get_hyperspace_state()` | `playing, progress, in_tunnel`: true while it runs, 0 - 1 through the tunnel and the exit together (1 when not playing), and true while the tunnel plays. |

| Field of `opts` | Default (tuned 2026-12-15) | |
|---|---|---|
| `time` | 2.5 | seconds for the whole exit (streaks to dots, FOV back, speed gone), 0.2 - 10 |
| `fov` | 0 | the FOV it starts at (vertical degrees, 20 - 150); 0 = no FOV kick |
| `fov_real` | false | true = change the real camera FOV (stretches your craft and the cockpit too); false = the background only |
| `keep` | 200 | things closer to the camera than this (your craft) are left out of the FOV squeeze and the tunnel, 1 - 100,000 |
| `streaks` | 2 | the streaks' starting length: they are out in the world (fixed directions round the way you are travelling, so turning moves them as real stars), each running on from its star away from the travel direction and shrinking back into it, a dot, then fading; 1 = 0.3 - 1.2 x the star's angle from the travel direction, 0 - 3, 0 = no streaks |
| `count` | 2 | how many (1 = 1500, up to 3) |
| `width` | 2 | thickness (1 = about 1.5 pixels at 1080 lines), 0.1 - 6 |
| `brightness` | 4 | 0 - 4 |
| `streak_colour` | `"#d1e6ff"` | `"#rrggbb"` or 0xRRGGBB |
| `blur` | 0.8 | the zoom blur at the start, 0 (none) - 1 |
| `flash` | 1 | the white flash at the start: 1 = full white, 0 = none |
| `flash_time` | 0.1 | seconds the flash takes to clear |
| `flash_colour` | `"#e8f2ff"` | `"#rrggbb"` or 0xRRGGBB |
| `speed` | 0 | extra forward speed at the start (units a second), held, then slowing hard to 0 over the last 45 % of `time`; 0 = no push. Your craft only (flying), and the game's chase camera with it |
| `distance` | 10000 | (arrive from far away) > 0: your craft and the chase camera jump back this far along its nose at the start, then cover it in `time`: full speed from the flash, then a hard brake over the last `brake` share of it (speed (1 - u)^2), arriving where it was when the exit began: everything ahead rushes up from tiny. Out of bounds is off while it runs (the `no_bounds` cheat, put back after). Replaces `speed`; 0 - 100,000. Keep it inside the level's far clip or things ahead are not drawn at the start |
| `brake` | 0.4 | the share of `time` spent braking at the end (also the `speed` push's slow down), 0.05 - 1; lower = a later, harder stop (the 3rd reference clip, 2026-12-18) |
| `centre` | `{0, 0}` | the spot the blur and the tunnel point out of, on the screen (-1 - 1 each way, y up); the streaks come out of the travel direction instead |
| `tunnel` | 2 | seconds of hyperspace tunnel before the exit (the clip: about 1.9), 0 - 30; 0 = the exit at once |
| `tunnel_spin` | 0.05 | the tunnel's turn round the middle, turns a second (minus = the other way), -2 - 2 |
| `tunnel_curl` | 0 | how much its beams curl round the middle (a swirl), -0.5 - 0.5; 0 = straight (as the clip) |
| `tunnel_speed` | 4 | how fast its light beams rush outward past you, 0 - 10 |
| `tunnel_colour` | `"#2b4dbd"` | the tunnel sky's blue, `"#rrggbb"` or 0xRRGGBB (the beams and the core are white; `brightness` is the streaks' only) |

```lua
-- drop out of hyperspace when the mission starts
events.on("mission_start", function() fx.hyperspace_exit{} end)  -- the tuned defaults (2026-12-15)
```

The `hyperspace_exit` mod (developer mod: F1 > GAMEPLAY > DEVELOPER > Developer mode) plays it on Keypad + (a 1.9 s
tunnel, then the exit), the fields above settings on its MODS page.

## Big bolts and blasts

Added 2026-12-09 (unbuilt; normal rebuild + CMake re-run: new big_bolt.cpp, replaces the first try's bombard.cpp and its
`bombard.*`, deleted 2026-12-13). Engine pieces for big laser fire from capital ships, usable by any mod or level script; the
`orbital_bombardment` mod below is built from them. Any level (the original missions too). Everything waits while the
game is paused and goes when the mission changes or Lua reloads (Ctrl+R). Engine: big_bolt.cpp.

| Function | What it does |
|---|---|
| `fx.bolt{ ... }` | A big laser bolt flying from `from` to `to`: a teardrop (round thick head, white middle, solid rim of its colour, a tail thinning to nothing; no glow drawn round it, the game's bloom and the lights do that), 30 wide at width 1. Returns its id, or `nil, why`. Next frame. |
| `fx.bolt_stop([id])` | That bolt (no id: every bolt) goes at once, without its `on_hit`. `true` when there was one. |
| `fx.superlaser{ ... }` | (2026-12-13) The Death Star's shot, timed as the Battle of Endor opening scene plays it (scene `l09/01c01`, frames 100-150 at 24 a second; `API\research\superlaser\SUPERLASER.md`). Seven thin beams from a ring round the dish come in one by one (0.1-0.8 s), meet in a point in front of it (0.9 s), the main beam reaches the target (1.25-1.46 s) and is cut off (1.9 s); the dish keeps glowing. Drawn by the engine (not the scene's own model), green with a white core; any level. The scene's sounds: charge 0x1F9 three times, fire 0x1F8, hit 0x1F6. It only draws and plays sound: the damage is the mod's (`on_hit`). Returns an id, or `nil, why` (8 at once at most). |
| `fx.superlaser_stop([id])` | That one (no id: all) goes at once, no `on_hit` / `on_end`. `true` when there was one. |
| `fx.blast{ x, y, z, radius = 200, damage = 400, owner, hurt_player = true }` | Next frame, everything within `radius` takes `damage` x (1 - distance / radius), the game's own damage (as a torpedo blast); `owner` = a handle that gets the kills (none by default); your craft too unless `hurt_player = false`. `true`, or `false, why`. |
| `env.cloud_flash{ x, y, z, radius = 1500, colour, brightness = 6, time = 0.6 }` | A flash of light inside the 3D cloud layer at that point, fading over `time` seconds (custom levels with clouds). `true`, or `false, why`. |

| Field of `fx.bolt{...}` | Default | |
|---|---|---|
| `from`, `to` | (needed) | `{ x, y, z }` or `{ x =, y =, z = }` |
| `ground` | false | true: `to` moves down (or up) onto the ground under it first |
| `colour` | `"#ff2a1a"` | `"#rrggbb"` or 0xRRGGBB |
| `width` | 1 | thickness, 0.1 to 10 |
| `length` | 600 | world units, head to tail end (times the square root of `width`) |
| `bolts` | 1 | more: a line of bolts one behind the other (gaps 2/3 of `length`) |
| `speed` | 3000 | world units a second |
| `cloud_glow` | 1 | 0 to 4: where it comes down through the cloud layer the clouds flash in its colour (3D clouds take it as light, the flat ones get a glow); seen from under the layer only the part under it is drawn, from over it only the part over it |
| `light` | true | with the lighting engine on (custom levels), its head and its cloud flash light the world |
| `on_hit` | none | `function(x, y, z)`, once, where it arrives (play an explosion there with `fx.effect`, hurt things with `fx.blast`) |

```lua
fx.bolt{ from = { x = x, y = y + 6000, z = z }, to = { x = x, y = y, z = z }, ground = true, colour = "#3cff4c",
            on_hit = function(hx, hy, hz)
                fx.effect("bombard_hit", hx, hy, hz, { scale = 2, colour = "#3cff4c" })
                fx.blast{ x = hx, y = hy, z = hz, radius = 200, damage = 400 }
            end }
```

| Field of `fx.superlaser{...}` | Default | |
|---|---|---|
| `from` | (needed) | the dish: `{ x, y, z }` |
| `sky` | false | (2026-12-14) the dish is in the sky backdrop: a direction from the camera, not a place. Every frame it is drawn `distance` out from the drawn view's eye in that direction, and its ring and glow are sized from `distance` (not the distance to the target), so it stays on a Death Star in the sky, at the same size, however far you fly. `sky = { dir = { x, y, z } }` or `sky = { yaw = , pitch = }` (degrees, yaw 0 looks along +z, 90 along +x, pitch up), plus `distance` (default 6000, 500 to 20,000: keep it inside the far clip); `sky = true` takes the direction from `from` as seen from the camera now. Endor's Death Star (OBJsky +0xEC, the picture sky09_ds) is drawn at 0.98 x the camera's place, so it creeps closer as you fly: the mod works out the direction and `dish` for each shot (see `superlaser_test`, and research\superlaser\ENDOR-DS-BILLBOARD.md). The target end stays in the world |
| `to` / `target` | (one needed) | the point it hits, or a handle it follows until the beam arrives |
| `time` | 1 | the pace: 2 = twice as slow (0.1 to 20) |
| `width` | 1 | the main beam's thickness (0.6 % of the distance, 9 to 450 units, times `width`) |
| `dish` | 1 | the size of the ring of beams and the dish glow (2 % of the distance, 30 to 1,500 units, times `dish`; with `sky`: 2 % of `sky.distance` times `dish`, Endor's sky Death Star: about 2). `from` must be nearer than the far clip |
| `colour` | `"#3cff4c"` | `"#rrggbb"` or 0xRRGGBB |
| `sound` | true | the scene's sounds (heard everywhere, as menu sounds) |
| `light` | true | with the lighting engine on, the hit glows while the beam is on |
| `linger` | 0 | seconds the dish glow stays after the shot |
| `on_hit` | | `function(x, y, z [, handle])` when the beam arrives (`handle`: the `target`) |
| `on_end` | | `function()` at the end (frame 150, plus `linger`) |
| `face` | none | (2026-12-14) the dish's own plane: `{x, y, z}`, the way the dish faces (out of it). The ring of seven beams lies in that plane at fixed angles and leans out along `face` to meet in front of it, whatever the target; the main beam goes from there to the target. None: the ring is square to the beam (as before) |
| `up` | `{0, 1, 0}` | (with `face`) where the ring's first beam points, kept square to `face` |
| `beam` | `"glow"` | the main beam's look: `"glow"` (three soft additive strips) or `"bolt"` (as `fx.bolt`: a solid rim of its colour, a white middle and a round head while it reaches out) |
| `art` | `"plain"` | (2026-12-14) `"cutscene"`: drawn with the Battle of Endor opening scene's own pictures (the green beam strip with its white-hot core for the seven beams and the main beam, its pale and green glow sprites on the dish), read from the disc the first time (`l09/01c01`); the plain look until they are read, or if they can't be. White by default (the pictures carry the colour); a `colour` tints them |

To try it: the `superlaser_test` mod (developer, 0.8.0), Keypad / fires at a ship in front of the camera. In the Battle of Endor the dish is the Death Star's crater, from the game's own numbers (`sky = { dir, distance }` with `dish` from how far off the Death Star's picture is, so the ring grows as you fly toward it; `face`/`up` = the picture's own, so the seven beams keep their angles; `beam = "bolt"`, `art = "cutscene"`); on other levels the direction saved with Keypad - (looking at it), else a dish ahead of the camera; Keypad * stops all. From the Lua console:

```lua
-- the Death Star fires at a cruiser and the mod finishes it
fx.superlaser{ from = { 0, 40000, 60000 }, target = cruiser, width = 2,
    on_hit = function(x, y, z, h) fx.effect("both", x, y, z, { scale = 8 }) world.damage(h, 1e9) end }
```

### The orbital_bombardment mod

`mods\orbital_bombardment` (0.4.0, all Lua): Left Ctrl + Left Shift + N bombards the spot `distance` ahead of your craft
(press again to stop): one big bolt at a time onto a random spot within the area radius, every 0.5 to 1 second (settings),
for `time` seconds. A Home One or Star Destroyer within 30000 whose middle is over the spot fires them (its `"bombard"`
node if the Ship Editor gave it one), in its side's colour; else they come from 6000 over the spot (always over the
cloud layer), 10 degrees off straight down, in the "Who fires" colour (red Rebels by default, green Empire). Each ends
in `objects\effects\bombard_hit.json` (in the mod: the game's own big bomb explosion, fireball and debris; edit it freely) and a `fx.blast`.
Since 0.4.0 the bolts are the game's own laser bolts (`weapon.shoot`: its red and green looks, its collisions), only
bigger: thickness 1 = width 12 (a fighter's laser is about 0.5), length up to 1,000; the ship above fires them, else your
craft. Their `bolt_end` (owner and direction matched) plays the explosion and the blast; the clouds flash where they
come through (`env.cloud_flash`). A bolt is sped up when it would run out of range (2 x its speed) before the ground.
Settings: who fires, seconds between bolts (least / most), lasts seconds, area radius, target distance, damage, blast
radius, beam thickness, bolt length, bolt speed, cloud glow, fire from capital ships, blasts hurt you.

### Beams and line tests (fx.beam, world.raycast)

Added 2026-12-18 (thread "Plan the B-wing converging laser mod"), C:\RedTwo\api big_bolt.cpp, 🟡 unbuilt (normal
rebuild, no CMake change). Generic: any mod or level script.

| Function | What it does |
|---|---|
| `fx.beam{ from, to, width = 4, colour = "#ff2a1a", core = 0.45, glow = 0, alpha = 1, caps = 1, light = true, time, fade = 0.15 }` | A straight beam that Lua drives, drawn as `fx.bolt`'s bolts: a solid rim of its colour, a white core (`core`: its share of the width, 0 none), round glows on both ends (`caps` x the width, 0 none); `glow` > 0 adds a soft glow round it (4 x as wide, soft edges; 2026-12-18: the first look's glow was a hard-edged band). Never thinner than a few pixels far off. An end (`from`, `to`) is a point `{x, y, z}` / `{x =, y =, z =}`, or rides an object: `{ attach = handle, offset = {right, up, forward} }` (its own axes, as `fx.emitter`'s `offset` and `world.to_world`), found again every frame and as it is drawn, so it stays on a ship that moves and turns; when that object is gone the beam fades out. `time` > 0: it fades out by itself after that many seconds (`fade`: how long fading takes). `light`: with the lighting engine on, its `to` end lights the world. Returns its id, or `nil, why`. At most 64. Waits while paused; gone when the mission changes or Lua reloads |
| `fx.beam{ ..., pulses = 0, pulse_speed = 1.5, pulse_size = 4, swirl = 0, swirl_wave, swirl_spin = 9, swirl_radius = 1.3 }` | (2026-12-20, B-wing focus cannon part 2) `pulses`: that many bulges slide along it from `from` to `to` (`pulse_speed` trips a second, `pulse_size` x the width long, 2.2 x the width thick; they fade in and out at the ends). `swirl` (0 none, 1 normal, up to 4 more arcs): short jagged electric arcs scattered at random all along it (out to `swirl_radius` x the width, default 0.7; one kink every `swirl_wave` world units, default 5 x the width; a new pattern `swirl_spin` x 2.2 times a second, default 9, about 20); drawn from the `from` end, the first 400 kinks. (First version 16:2x UTC: a regular twist; smaller and random.) Both work in `fx.beam_set` too. |
| `fx.beam_set(id, { from, to, width, colour, core, glow, alpha, caps, light, time, fade })` | Changes it: any field left out stays as it is (`time` starts its clock again). Move an end every frame for a beam that sweeps. `true`, or `false, why` (`"no such beam"`, `"it is fading out"`) |
| `fx.beam_stop([id [, fade]])` | Fades it out over `fade` seconds (default its own `fade`; 0: at once). No id: every beam. `true` when there was one |
| `fx.beams()` | `{ {id, from = {x, y, z}, to = {x, y, z}, fading}, ... }` |
| `world.raycast(from, to)` / `world.raycast{ from, to \| dir + range = 5000, objects = true, ground = true, ignore = {handles}, ignore_player = true }` | The first thing the line from `from` meets: `{ x, y, z, nx, ny, nz, distance, kind, handle }`, or `nil`. `kind` `"ground"`, `"water"` or `"object"` (`handle`: its game handle; a Star Destroyer's guns, bridge and bubbles are their own objects). The game's own test, asked as a laser bolt asks it (CollisionRay 0x7FCACF80 -> CollisionSweep 0x7FCACD0C, flags 0x2 objects + 0x4 / 0x8 ground (0x4 = the heightmap ground, added 2026-12-20: before that only water and world shapes were found), the bolts' category list), so solid placed models, tree trunks, SOLID shields and a custom level's water count too (model_collision.cpp's hook). `objects` / `ground` = false leaves those out; `ignore`: up to 16 handles it passes through; your craft is passed through unless `ignore_player = false`. Any time Lua runs on the game thread |

```lua
-- a red beam from 30 units in front of the craft to whatever is ahead, moved every frame
local me = player.get_handle()
local id = fx.beam{ from = { attach = me, offset = { 0, 0, 30 } }, to = { 0, 0, 0 }, width = 8 }
events.on("update", function()
    local x, y, z = world.to_world(me, 0, 0, 30)
    local hit = world.raycast{ from = { x, y, z }, dir = world.get_rotation(me).nose, range = 6000 }
    if hit then fx.beam_set(id, { to = { hit.x, hit.y, hit.z } }) end
end)
```

### The bwing_focus_cannon mod

0.6.0 (2026-12-20, 🟡 untested): where the main beam touches a ship it leaves a burnt trail that glows red as it cools: `fx.scorch` every damage step (0.1 s) with `glow_colour` = the beam's colour, `heat` = setting `trail_glow` (10 s), `size` = `trail_size` (9; 0 = none); close marks join and grow, so a sweep leaves a line. 0.5.1: bigger tip glows (0.35 / caps 2.8), the swirl became small random arcs, the FOCUS bar shows only while the beam is on that capital ship.

0.5.0 (2026-12-20, thread "Improve the B-wing focus cannon, part 2", 🟡 untested, needs the exe with `fx.beam` `pulses` / `swirl` and the HUD `laser` icon; an older exe draws it without them and a plain bar gauge): the four gun beams shoot into the focus ball almost at once (`tip_stagger` 0.06 s apart, each there in `tip_travel` 0.08 s), then the ball charges (`charge_time` 1.5 s): it grows and brightens, `sparks` (12) are sucked into it faster and faster, `pulses` (2) bulges run down each gun beam into it. Full: a one-frame white-hot flash, then the main beam (`beam_width` 1.5, was `width` 2) with an electric `swirl` (1). Smaller tip glows (width 0.3, caps 1.1) and ball (0.7). A laser gauge (`hud.panel` icon `laser`, "focus_gauge", bottom right, `gauge_x` 92 / `gauge_y` 14 HUD units in from the corner, setting `gauge`) shows the charge (CHARGING), the shot left (seconds, draining) and the cooldown refilling; READY, or WINGS while they are closed; only while you fly the B-wing. Settings `dot_interval`, `converge_delay`, `converge_time` are gone.

0.4.0 (2026-12-20): **hold B** (the secondary) fires it. Setting `trigger` `"hold_b"` (default): while you fly the B-wing with its wings open the mod calls `player.set_charged_shot("lua", false)` and starts on `charge_start` / stops on `charge_release` ([Hold-B charged shot](#hold-b-charged-shot-playerset_charged_shot-charge-events)), so the B-wing's own ion shot makes way; wings closed, it is the ion shot again. `"key"`: Backslash only (as before), `"both"`: either. A tap of B still fires the normal secondary.

Added 2026-12-18 (developer, 0.2.0, 🟡 untested; `build\windows\mods\bwing_focus_cannon`, Lua only over `fx.beam` and
`world.raycast`). Flying the B-wing with its wings **closed** (attack mode), hold **Backslash**: a glowing dot lights on
each gun tip in turn, 0.5 s apart (head, left arm, right arm, the fourth), 1 s after the last the four send their beams
into one point about 40 units in front of the nose (0.25 s), and the main beam shoots from that point (range 6000; 0.3.6: the gun beams' soft red glow, thicker, setting `width` 2; the cutscene action `focus_cannon` has `beam = "bolts"` for a stream of game laser bolts instead) for
about 10 s or until you let go (letting go while it charges cancels it, no cooldown). It scorches what it lands on: what
it touches takes 3000 damage a second (kills are yours), the ground blasts (`fx.blast`, radius 120) and smoulders
(`objects\effects\focus_hit.json`), hulls keep burning spots (`fx.emitter` `damage_fire`, up to 10, 12 s). Steer to
sweep it. A capital ship (the `enemy_capital` / `friendly_capital` classes, or a bound radius of 400 or more; a Star
Destroyer's guns, bridge and bubbles count as the ship) kept in the beam for 10 s without a break (a gap over 0.3 s starts
again; a red FOCUS bar over it fills) is destroyed: a Star Destroyer through `core.actions` `"blow_up"`, any other with a
lethal `world.damage`. Cooldown 8 s plus half the shot's length. Gun tips: the B-wing's Ship Editor nodes tagged `focus`
(sorted by name: head, left arm, right arm, fourth), else a cross round the nose (setting "spread"). Sounds 505 / 504 are
the Death Star's charge and fire (loaded in the Battle of Endor; set 0 elsewhere if wrong). Every number is a setting on
the MODS page.

## Capital ship crashes

A killed capital ship (classes 0x64..0x6A: medical frigates, blockade runner, rebel transport, Mon Cal cruiser, Home
One, Imperial tanker) goes down burning instead of blowing up at once: `mods\capital_crash`, a **pure Lua mod** since
API 2.5 (2026-12-12; rule: mods shouldn't touch the code base. It was capital_crash.cpp with a `crash.*` table, both
gone, no wrapper). The mod asks the engine to keep killed ships (`world.set_keep_on_death`), and on `object_destroyed`
with `kept` true it makes the ship a puppet (`world.set_puppet`), stops its guns (`world.set_weapons_on`), and each
frame drops the nose, rolls and sinks it (`world.set_rotation`, `world.set_position`, `world.set_velocity`) with fires,
smoke and hull pops (`fx.emitter`, `fx.effect`). On ground maps (`terrain.get_height`) it ends when it reaches the
ground: `world.explode` (the game's own explosion), bigger blasts, `fx.blast` round the spot, `world.remove`. In space
it drifts and tumbles, then ends the same way. The kill counts at once (the death script and kill stats run before
Killed). MODS page settings as before (on, objective ships, rebel / imperial, effects, size, pitch, roll, fall
speed-up, space seconds, impact damage). Up to 16 at once. A ship a script hides or removes just stops burning.
Ctrl+R mid-fall leaves that wreck where it is. Decode: API\research\capital-crash\CAPITAL-CRASH.md.

The calls (any mod can use them):

| Function | What it does |
|---|---|
| `world.set_keep_on_death(h or {class = id}, on [, {skip_scripted, only_crash}])` | When killed, the object is **kept** (health 0, no explosion, not removed) for Lua to finish; `object_destroyed` still comes, with `kept` true. `skip_scripted`: objects whose level record has a death script (most objective ships) die the game's way. `only_crash`: only objects whose stats `DeathStyle` is `"crash"`. `DeathStyle` `"explode"` is never kept; `"crash"` is kept by any rule. Capital ships for now (their shared Killed 7FD079B4); other families need their own hook. Until Lua reloads. `true`, or `false, why` |
| `world.get_rotation(h)` | `{ right = {x, y, z}, up = {...}, nose = {...}, yaw, pitch, roll }`: its rows (unit length) and the same in degrees (yaw 0 = +z, 90 = +x; pitch nose up +; roll right wing down +). `nil, why` |
| `world.get_node_position(h, node)` | (2026-12-14) `x, y, z`: where node `node` of the object's model is now in the world, its animation included (an AT-AT lying down, a walker's turned head), through the game's own ModelNodeMatrix 7FC1171C. Nodes are the model's own numbers (the AT-AT's head is `0x93`, its neck `0x87`-`0x89`); `0` is the object itself. `nil, why`: no such object, no model, no such node. model_nodes.cpp. |
| `world.set_node_hidden(h, node [, on = true])` | (2026-12-14) `true`, or `false, why`: that node's pieces of the object's model are not drawn (their matrix is collapsed to a point for the draw; collision, `get_node_position` and the animation still see the real one). `false` shows it again. Any model; the AT-AT's head is `0x93`, its chin guns `0x8E` / `0x91`, neck `0x87`-`0x89`, body `0x99`. Gone when the object is, and on a Lua reload. Its shadow may stay. model_nodes.cpp. |
| `world.is_node_hidden(h, node)` | (2026-12-14) `true` while `set_node_hidden` hides it. |
| `world.set_rotation(h, t)` | Turns any object to exactly `t`: `{ nose, up }` (vectors; `right` is worked out, all made square) or `{ yaw, pitch, roll }` (degrees). Its drawn size is kept; its draw pose and collision follow. An awake object's own update may turn it again: a puppet keeps it. `true`, or `false, why` |
| `world.set_velocity(h, x, y, z)` | Its velocity (+0xB4, units a second) and speed (+0xC0). What the game's movement and other ships' aim read; a puppet does not move by it. `true`, or `false, why` |
| `terrain.get_height(x, z)` | The ground's height there (the game's GroundHeightAt?, what walkers stand on), or `nil`: no ground (space, off the map, the menus). Works from events, timers, key bindings and the console (custom levels: the game's own collision ground under the drawn terrain) |
| `terrain.get_liquid()` | The level's liquid plane (2026-12-15, research `API\research\maw-lava\MAW-LAVA.md`): Kothlis's sea, the Maw's lava, the Academy's water; `nil` on a map without one (most, space). `{ style, height, color, glow_color, bump, flow_angles, base_fade, fade_near, fade_far, warp_scale, warp_speed, splash_color }`: `style` `"lava"` or `"water"`, `height` the plane's world y, `color` / `glow_color` `{r, g, b, a}` 0-255 (the surface colour and its second, deep / glow colour), `bump` `{a, b}` (the two moving bump layers' scale), `flow_angles` `{x1, y1, x2, y2}` degrees (their flow directions), `fade_near` / `fade_far` (the distances it fades over), `base_fade`, `warp_scale` / `warp_speed` (the wobble of model materials bent by it). `splash_color` `{r, g, b, a}`: the spray where shots and craft hit it (the game shipped white water spray on every level, the Maw's lava too; the `fix_lava_splashes` option, on by default, makes lava's orange; a colour set here wins over both, `reset_liquid` drops it). The flying-low wobble over the Maw's lava is not this plane: it is the craft's ground wash (research section 3). The game's own plane only: a custom level's own ground draws its water itself (`terrain.set_look` `water`). |
| `terrain.set_liquid(t [, seconds])` | Changes any of those, at once or fading over `seconds`. `style = "lava"` / `"water"` makes the surface again with that style's own textures and numbers (the Maw's lava, Kothlis's water); when this level hasn't got them they are loaded from the level that has (a moment the first time: the swap shows a few frames later, and values set in the same call are replaced by the style's own). A swap to lava turns the splashes orange too (the `fix_lava_splashes` option) unless a `splash_color` was set. Only for this run of the level: the next load is the level's own. `true`, or `false, why`. |
| `terrain.reset_liquid([seconds])` | The level's own style and values back. `true`, or `false, why`. |
| `terrain.is_in_liquid(x, y, z)` | `true` when the point is under the liquid plane and over the ground there (an object in the lava / sea). |
| `world.explode(h)` | Next frame, its class's own explosion where it is (fireball, debris; capital ships so far: OBJcapital::Explode? 7FD07CAC). The object stays. `true`, or `false, why` |
| `world.remove(h)` | Next frame, the object goes (its own Remove, ObjectRemove? 7FC0CFC8): any object, not your craft. A kept wreck: `world.explode` then `world.remove` |
| `world.info(h).hidden` | `true` while a mission script has hidden / disabled it (+0x7A) |

`world.get_radius` is `world.info(h).radius` (its bound sphere), and pausing is `update`'s dt of 0.

## Space debris

Wreckage stays in space battles (src\runtime\space_debris.cpp, mods\space_debris; step 1 of the debris mod). When a TIE breaks apart, the game throws 1-4 wing/hull pieces (OBJtieWingDebris) that normally fade away after a few seconds. With debris on, a piece with no ground under it (space) is kept: its life never runs out, gravity is cancelled, it slows down to a drift and a lazy spin, and its smoke trail stops after `smoke_time`. Past `max` pieces the oldest fade away the game's way. Ground maps keep the game's own pieces.

| Call | Returns | What it does |
|---|---|---|
| `debris.set{ on, max = 120, keep_time = 0, drift = 12, settle = 4, spin = 0.4, smoke_time = 3 }` | `true` | Settings (keys left out keep their value). `keep_time` seconds a piece stays (0: the whole battle); `drift` the speed it slows to; `settle` seconds to slow down; `spin` radians a second it slows to; `smoke_time` seconds of smoke trail. |
| `debris.get()` | table | The settings. |
| `debris.count()` | number | Pieces kept now. |
| `debris.clear()` | number | Every kept piece fades away now; how many. |
| `debris.pull(x, y, z, radius, speed)` | number | (2026-12-22) Every wreck piece within `radius` flies to the point at up to `speed` and stays there while you keep calling it (each frame; let go 0.25 s after the last call). Works with debris off too. How many. |
| `debris.burst(x, y, z, radius, speed)` | number | (2026-12-22) Every wreck piece within `radius` is thrown out, each its own way at 0.5 to 1 x `speed`, and fades after 3-6 s. How many. |

Lua reload (Ctrl+R) turns debris off and lets kept pieces fade.

## Voice lines and subtitles

(The mission announcer's on-screen texts: "Mission texts (announcer)", `hud.announce` / `hud.counter`.)

Added 2026-12-01, 🟡 not tried in game yet (needs the hooks.txt rebuild: `hle VoiceStart`). Code:
`src/runtime/lua_voice.cpp`. Tells mods when a voice line (radio, wingmen, cutscene, commentary) starts and
stops, so a mod can show subtitles. The sample mod `mods\subtitles` does that.

The game plays one voice line at a time from a queue of 16: VoiceUpdate 7FD52054 starts the next queued line with
VoiceStart 7FD521EC and keeps its handle until the line ends. A line's **id** is the script id (as r2scripts'
"voice N", the overlay's "voice line N" and `API\research\sounds\voice-all.txt`). Only ids 1 - 3947 can play.
The events come at the next frame, in the menus too (mission select briefings), but HUD panels only show in a
mission.

| Function / event | What it does |
|---|---|
| `events.on("voice_start", fn(id, info))` | A line started. `info.category` is the game's voice category (0 - 6), `info.kind` its name: `script` (mission script, upgrades, briefings), `pilot`, `wingman_hit`, `cutscene`, `sequence`, `wingmen` (answers to your orders), `commentary`. |
| `events.on("voice_end", fn(id))` | That line stopped: finished, cut off, or another one started. |
| `voice.playing()` | The id playing now, or `nil`. |
| `voice.play(id)` | Queues a line as a mission script's "voice N" does (category 0); it plays after the lines before it. In a mission only. `false` when the id is not 1 - 3947. (`voice.play_order(id)` queues it as a wingman order line instead.) |
| `voice.kind(category)` | The kind name of a category number. |

```lua
events.on("voice_start", function(id, info)
    log("voice " .. id .. " (" .. info.kind .. ")")
end)
```

### The subtitles mod

`mods\subtitles` shows each line's text at the bottom of the picture in a `hud.panel` (`align = "center"`,
`cutscene = true`, so it also shows in movie cutscenes and hides with the HUD). The text is in
`mods\subtitles\text\en.lua` as `[id] = { "text", seconds, "speaker", tag = "DEATH" }` (`tag`: `DEATH`, `FRIENDLY_FIRE` or
`TAKING_DAMAGE`, only for the editors, never shown): machine transcribed (Whisper) from the game's voice
bank, with a list of name fixes (Wedge, TIE, Crix Madine, Rho Group, Kothlis, ...). Some words are still wrong: edit
the file to fix them (or make another language's file the same way). Long lines show a page of rows at a time,
timed to the speech. Version 0.2.0 shows who is talking ("Luke: ...") in that speaker's color: the third value in en.lua,
guessed from the voice (speaker fingerprints matched to known lines), so some names are wrong; unknown speakers show
as Wingman / Pilot / Radio. Colors are a setting ("Luke=orange, Wedge=green, ..."). Settings (MODS > Mod settings): which lines (radio, cutscenes, chatter), size, color, backing,
height, letters per row, rows at once, a kind tag. Left Ctrl + V plays a random line to try it. No subtitles for
the mission select briefings (no HUD in the menus) or the developer commentary (only its first 29 s were
transcribed).


## Every frame and timers

Code that runs over time: every frame, after a delay, or again and again. Code:
`src/runtime/lua_update.cpp`. Added 2026-12-01, 🟡 not tried in game yet. The sample mod
`mods\update_test` shows all of it (Left Ctrl + U in a mission).

### events.on("update", function(dt, real_dt))

Runs every frame, in the menus and in a mission, after the game's own frame step.

| Argument | What it is |
|---|---|
| `dt` | In a mission: game seconds this frame. Slowed by `game.get_speed` and the `game_speed` cheat, `0` while the game is paused, next to nothing while a mod holds it (`game.set_hold`). In the menus: real seconds. |
| `real_dt` | Real seconds since the last frame, always (at most 0.25: a level loading is one long frame) |

```lua
local t = 0
events.on("update", function(dt)
    t = t + dt
    if t > 30 then t = 0; log("30 game seconds") end
end)
```

Keep it short: it runs about 60 times a second, and see [Frame time](#frame-time) below. Use
`player.craft()` or `game.state()` to tell where you are. Menu functions (`menu.open`, ...) called
from it act at the next menu frame.

### timer.after(seconds, fn [, options]) / timer.every(seconds, fn [, options])

`timer.after` runs `fn(id)` once, `seconds` from now. `timer.every` runs it every `seconds` (`0`:
every frame) until it is cancelled or `fn` returns `false`. Both return the timer's id. `seconds` is
0 to 86400. A mod can have 256 timers.

| Option | What it does | Default |
|---|---|---|
| `real` | Real time: runs on while the game is paused, held or slowed | `false` in a mission, `true` in the menus |
| `keep` | The timer stays after the mission ends | `false` |

A timer made in a mission runs on game time (it slows with `game.get_speed` and waits while paused) and is
dropped when the mission ends (`mission_end`), unless made with `keep = true`. A timer made in the menus
runs on real time. A late timer runs once, not once for each time it missed.

```lua
events.on("mission_start", function()
    timer.after(3, function() player.swap_craft("ywing") end)   -- after the fly-in
end)
local id = timer.every(1, function() log("tick") end)
```

### timer.cancel(id)

Stops one of the mod's own timers. `true` if it was running.

### timer.time() / timer.game_time() / timer.frame_ms()

`timer.time()`: real seconds since the mods started. `timer.game_time()`: game seconds since this
mission (or its part) started, `nil` outside a mission. `timer.frame_ms()`: how many milliseconds a
frame this mod's Lua took, on average over the last second (all its code: update, timers, events,
bindings, windows).

### Frame time

Red Two times every call into a mod.

- **One call** (an update, a timer, an event, a button) may run 0.25 s, and loading a mod's file 2 s.
  Past that it is stopped as an error and the mod is turned off (a loop that never ends). The old
  limit of 20 million Lua instructions stays as well.
- **Each frame**, averaged over a second: a mod over **1 ms** a frame gets a line in `debug\lua.log`
  (at most every 10 s). A mod over **4 ms** a frame for **3 seconds in a row** is turned off, like a
  mod with an error: the log and the launcher's MODS page say why. One slow frame (a screen being
  built) never turns a mod off. A frame at 60 fps is 16.7 ms for the whole game, so aim well under 1 ms.
- The time counts only the mod's own code: when it calls into another mod (an event that mod handles),
  that time counts to the other mod. Time in the game's own functions that the mod calls counts to
  the mod.
- For testing, `R2_LUA_WARN_MS`, `R2_LUA_LIMIT_MS` (0: never turned off) and `R2_LUA_CALL_MS`
  (0: no limit per call) change the numbers.

### The Custom Missions room (missions)

CUSTOM MISSIONS on the main menu (the `custom_levels` mod) opens the Custom Missions room: a copy of the game's
mission select room (the rotating briefing room, its pilots, camera flight, lights and music) with all of the
mission grid taken out (no cells, pictures, texts, craft choice or briefing voice). A mod window (`ui.window`) in
the middle lists the custom missions. Code: `src/runtime/custom_missions_room.cpp` (the room),
`src/runtime/mission_select.cpp` (the hooks, the Lua requests). Notes: `API/research/mission-select/CUSTOM-ROOM.md`.
Added 2026-12-02; the separate-room copy 🟡 not tried in game yet.
Plan: Mission select: mod hooks plan.

| Function | Does |
|---|---|
| `missions.open_room(fn [, name])` | From the menus: opens the room. `fn` runs once it is up (open your `ui.window` there). `true`, or `false` and why. `name` (2026-12-22): opens it as another screen, not Custom Missions: `nav.current` says that name, and `fn` is not run again after a custom level |
| `missions.on_room(fn)` | `fn` fills the Custom Missions room when it comes back by itself and `open_room`'s function is gone (every script started again: Ctrl+R, or leaving a map with its own mods). The last one given counts. 2026-12-22, untested |
| `missions.in_room()` | `true` while the room shows |
| `level.load(id)` | In the room: leaves it straight into that custom level's host (no hangar yet), as `level.load`. `true`, or `false` and why |
| `missions.leave()` | In the room: leaves it, back to the main menu |

QUIT in a custom level started from the room (or `level.exit()`) comes back to the room, and the function given to
`missions.open_room` runs again, so the mod's list opens as before (after a Ctrl+R reload that function is gone and `missions.on_room`'s runs; without one
the room then shows with no window, and B leaves). 🟡 Added 2026-12-02, untested.

In the room the controllers belong to the mod's window, and `ui.window` works there (it otherwise only works
in a mission). The `custom_levels` mod's window uses `style = "hologram"`. With no mod window open, B leaves the room. The room never writes the save. The window closes by itself when the room closes. Hangar styles and missions in the real
mission grid come later (see the plan).

```lua
menu.extend("main", { text = "CUSTOM MISSIONS", on_select = function()
    missions.open_room(function()
        ui.window("custom_missions", { title = "CUSTOM MISSIONS", anchor = "center", columns = 1,
            items = { { text = "BLANK TEST LEVEL", on_select = function()
                ui.close("custom_missions"); level.load("custom_levels/blank") end },
                { text = "BACK", cancel = true } },
            on_cancel = function() ui.close("custom_missions"); missions.leave() end })
    end)
end })
```

---

### Play modes on the mission select

Added 2026-12-05 (first user Rogue Elites), 🟡 untested. Code: `mission_select.cpp` (the hook), `lua_player.cpp`
(the Lua), `menus\mission_modes.lua` (the choice). Once any mod adds a play mode, picking a mission picture on the game's
own mission select doesn't start it: a window asks PLAY NORMAL (hangar and craft select, as always) or one of the modes.
A mode with `hangar = false` goes straight into the mission in its own craft, the game's L + R + A. While the window is
up the mission select reads no pad (its cursor stays).

| Function | What it does |
|---|---|
| `missions.add_mode{ id, text, hangar = true }` | Adds a mode (the same id replaces it; 6 at most). `true`, or `false` and why. Mods add theirs when they load |
| `missions.remove_mode(id)` | Takes it off |
| `missions.modes()` | `{ {id, text, hangar}, ... }` |
| `missions.start([mode])` | Starts the picked mission: no mode = PLAY NORMAL. `true`, or `false` and why (`"no mission picked"`) |
| `missions.cancel()` | Back to the mission select, nothing started |
| `missions.prompting()` | `true` while a picked mission waits for `play` / `cancel` |
| `missions.mode()` | In the mission: the mode it was started in, `nil` for normal (cleared at the next mission select) |

```lua
missions.add_mode({ id = "rogue_elites", text = "ROGUE ELITE MODE", hangar = false })
events.on("mission_start", function(level)
    if missions.mode() == "rogue_elites" then cheats.set("enemy_damage", 2) end
end)
```

## Pause menu

The game's own pause menu (START in a mission) can get rows from mods, and pages of the mods' own.
They are made of the game's own pause menu rows, so they look and behave like the rest: same font,
colours, highlight, fade, cursor, sounds, and B goes back. Code: `src/runtime/lua_pause.cpp`.

The mouse works on every pause page, the game's and the mods' alike: pointing at a row selects it,
a left click on a row is A (a click beside the rows does nothing), a right click is B and the wheel
moves up / down. While a volume is being set (A on MUSIC / SOUND FX / SPEECH VOLUME), hold the left
button and drag sideways to change it (letting go ends it), or turn the wheel.

The first page always ends with **QUIT TO DESKTOP** (built in, 2026-12-24, BUGS 2.254): a page with YES / NO, NO selected.
YES closes the game as the main menu's quit does (memory card and save states written first). It takes none of the mods'
rows or pages. Texts: `PAUSE_QUIT`, `PAUSE_QUIT_SURE`, `PAUSE_YES`, `PAUSE_NO` in `menus\text\`.

### pause.add(row)

Adds a row to the first page, under SOUND SETTINGS. Up to 4 rows (all mods together); the game's rows
move closer together to make room. A row with the same `id` (or the same text) replaces the old one.

```lua
pause.add({ text = "SWAP SHIP", on_select = function() ... end, close = true })
pause.add({ text = "MOD OPTIONS", page = "my_options" })   -- opens a page (pause.page)
```

| Field | What it does |
|---|---|
| `text` | The row's text, or a function that returns it (asked each time the page shows and after each press on it) |
| `id` | A name for `pause.remove` (default: the text) |
| `on_select` | Runs when A is pressed on the row |
| `page` | Opens this page (after `on_select`) |
| `close` | `true`: the pause menu closes afterwards, as CONTINUE |
| `choices`, `value`, `on_change` | A row with choices, as below |

### pause.page(name, def)

A page of the mod's own, opened by a row's `page` or by `pause.open`. BACK is added at the end; B and
BACK go back to the page it came from, with its row selected. Up to 10 rows a page and 8 pages.
Calling it again with the same name changes the page (shown the next time it opens).

```lua
local shots = 0
pause.page("my_options", {
    title = "MOD OPTIONS",          -- (default "PAUSED") text or function
    back = "BACK",                  -- (default) the last row's text
    rows = {
        { text = "AUTO FIRE", choices = { "OFF", "ON" }, value = 1,
          on_change = function(value, choice) print("auto fire " .. choice) end },
        { text = function() return "SHOTS " .. shots end, on_select = function() shots = shots + 1 end },
        { text = "MORE", page = "my_more" },
        { text = "RESUME", close = true },
    },
})
```

A row with `choices` shows `TEXT: CHOICE`. Left / right (and A) step through the choices, wrapping;
`on_change(value, choice)` gets the new one (`value` counts from 1).

### pause.open(name) / pause.close() / pause.remove(id)

`pause.open` shows a page while the pause menu is open (from an event or a binding); `pause.close`
closes the pause menu as CONTINUE does; `pause.remove` takes a row of `pause.add` away.

### pause.is_open() / pause.shown()

`pause.is_open()`: the pause menu shows. `pause.shown()`: the name of the mod page showing, or `nil`
on the game's own pages.

Note: the ship swap crashed while the game was paused, so a SWAP SHIP row should close the pause menu
(`close = true`) and open its panel from the `pause_close` event.

### pause.set_emblem(model [, opts]) / pause.get_emblem()

Added 2026-12-15 (pause_emblem.cpp, native_model.cpp; FULL rebuild: hooks PauseMenuOpen 7FCDADEC and PauseMenuClose 7FCDAFE0).
`pause.set_emblem("name")` shows a model (`objects\models\<name>.glb`, a mod's too) in the middle of the pause menu in place of
the Rebel insignia, from the next time the menu opens (`pause_open` is in time: it comes before the emblem is made).
`pause.set_emblem(nil)`: the game's own. `pause.get_emblem()`: the model name, or `nil`. A mod reload clears it.

| Option | Default | Meaning |
|---|---|---|
| `fit` | `true` | Centred and scaled to the Rebel insignia's width and height (its depth by the same scale) |

The model is made into a game model with the insignia's own materials, so the game draws it as its own: the gold, the movie
clips on its face, the light and the turn. Model rules: front +Z (Blender -Y), Y up; the face's material named `movie` (or
`redmovie`) with UVs 0..1 over the face (u falls with x, v rises with y); every other material is the rim; at most 65535 vertices
a material. When it can't be used (no file, too big) the game's insignia stays and the log says why (once a model).
Format: `API\research\pause-medal\NATIVE-MODEL.md`. Example: the `empire_pause_emblem` mod (Empire side only / always / never).

```lua
events.on("pause_open", function()
    pause.set_emblem(player.get_team() == "imperial" and "empire_pause_emblem" or nil)
end)
```

### pause.set_text(key, words) / pause.get_text(key)

Added 2026-12-16 (lua_pause.cpp `textFor`, through the TextLookup hook). A pause menu text by its key, the part after
`PauseMenu/`: `words` show from the next time the menu makes that text; `nil` or `""` = the game's. Only the words
change: the row does what the game's does. At most 4 keys at once. Cleared when the mods reload and when a custom
level loads or ends. `pause.get_text(key)`: the words set, or `nil`. Keys (`API\research\pause-menu\PAUSE-END-CHALLENGE.md`):

| Key | Text |
|---|---|
| `Main/Abort` / `Main/AbortTraining` | the abort row (ABORT, or END TRAINING in training) |
| `Abort/Abort` / `Abort/AbortTraining` | the title of the abort page (the YES / NO page) |
| `Abort/Sure`, `Abort/yes`, `Abort/no` | that page's question and answers |
| `Main/Continue`, `Main/gSettings`, `Main/sSettings`, `Main/Paused` | the other rows of the first page |

The game picks the `...Training` row in training (level l00). Custom levels play inside a host level, often l00, so
since 2026-12-16 a custom level gets the plain texts there (ABORT, or the words set for the plain key). Challenge maps
set `Main/Abort` END CHALLENGE and `Abort/Abort` END CHALLENGE? while a run is on. To make YES do something
else than quit, see the `pause_quit` event.

```lua
pause.set_text("Main/Abort", "END CHALLENGE")
pause.set_text("Abort/Abort", "END CHALLENGE?")
pause.set_text("Main/Abort", nil)        -- the game's again
```

---

## profile

The game's own save, the one on the memory card: read only. A Lua menu uses it to show or hide rows
the way the game's screens do (Special Features only lists what is unlocked). The values are read
from the game's memory each time, so they are current (a passcode entered a moment ago shows).

| Function | What it gives |
|---|---|
| `profile.pilot()` | The current pilot (save slot) number, 0–7, or `nil`. Before a save is picked it reads 0. |
| `profile.unlocked(name)` | `true` or `false` for one unlock (names below). An unknown name is an error that lists them. |
| `profile.unlocks()` | A table of every name below with `true` / `false`. |
| `profile.upgrade(type)` | `true` if the current pilot has that tech upgrade: `profile.upgrade(tech_upgrades.ADVANCED_LASERS)` (types 0–10, see [Constants](#constants); only lasers and shields are confirmed names). All `true` with the all-upgrades passcode. |
| `profile.medal(mission)` | The current pilot's medal byte for mission 0–16. **Untested:** the place comes from a static read; what each value means (bronze, silver, gold) still needs a check with a known save. |
| `profile.craft_codes()` | The craft passcodes' bits (+0x658 bits 0x400–0x40000 and 0x200000), as a number. Which bit is which craft isn't mapped yet. |
| `profile.flags()` | `{ unlocks = n, cheats = n }`: the two raw flag words, for finding out what a bit does. |

Unlock names:

| Name | What it is | Where |
|---|---|---|
| `credits`, `documentary`, `commentary`, `art_gallery`, `music_hall`, `ace_mode` | The Special Features rows (each shown once unlocked) | +0x658 bits 0x1, 0x2, 0x8, 0x10, 0x20, 0x40 |
| `commentary_on`, `ace_mode_on` | Switched on in Special Features | +0x658 0x100, 0x200 |
| `all_missions` | Every main and bonus mission open (the passcodes) | +0x654 0x1 and 0x10000–0x100000 |
| `main_missions` | The main ten open | +0x654 0x1 |
| `bonus_mission_1` … `bonus_mission_5` | One bonus mission open | +0x654 0x10000 … 0x100000 |
| `all_upgrades` | Every tech upgrade at its best | +0x654 0x2 |
| `infinite_lives`, `black_and_white` | The passcode cheats (not kept in the save) | +0x654 0x8, 0x8000 |

Missions opened by playing (not by passcode) and the pilot's name are not readable yet: their place
in the pilot record still needs decoding (research/profile/PROFILE.md).

### Showing a row only when it is unlocked

Two item fields (see [Items](#items)) leave a row out while something is not true. Both are checked
each time the screen opens (and on `menu.refresh()`):

```lua
{ key = "FrntEnd_opts_specialFeatures_musicHall", unlock = "music_hall", go = "music_hall" },
{ text = "SECRET", visible = function() return profile.medal(3) >= 2 end, on_select = open_secret },
```

`unlock = name` takes the names above. `visible = function()` hides the row when it returns `false`
or `nil` (or the mod has failed).

---

## settings: engine options

Red Two's own gameplay options: the ones the engine itself reads, kept in `settings.ini` with the
launcher's settings, so they work with or without mods.

| Function | What it does |
|---|---|
| `settings.get_engine(name)` | `true` or `false` |
| `settings.set_engine(name, on)` | Changes it and saves `settings.ini`. Only for the names marked below; the others are the player's to change in the F1 menu. |
| `settings.list_engine()` | `{ { name = "auto_aim", writable = true }, ... }` |

| Name | Mods can set it | What it is |
|---|---|---|
| `auto_aim` | yes | The game's aim assist (LaserAutoAim 0x7FC6D310: each laser shot bends up to 1 degree toward a target within 3.6 degrees of the nose). Off = shots go straight. Also an F1 row: Gameplay > FLIGHT > Auto aim. |
| `fix_missile_targets` | yes | Original bug fix (on by default): homing missiles and torpedoes drop a lock on their own side or on neutral objects (hle_game.cpp HomingTargetTrack). Off = the original game. Also an F1 row: Gameplay > ORIGINAL GAME BUGS > Missiles chase enemies only. |
| `fix_lava_splashes` | yes | Original bug fix (on by default, 2026-12-15): lava planes (the Maw's, or one `terrain.set_liquid` swapped to lava) throw orange splashes instead of the game's white water spray (liquid.cpp). A `splash_color` set by a mod wins. Off = the original |
| `fix_shadow_stripes` | yes | Original bug fix (on by default, 2026-12-15): a ship's self-shadow no longer draws dark stripes over its own lit panels (the A-wing's fins; the 8-bit depth test moved toward the sun by `shadows.json` "ship_bias"). Off: the original striped look |
| `fix_bolt_cutoff` | yes | Original bug fix (on by default, 2026-12-15): a laser bolt's streak runs into what it hits. Off: cut flat and gone a frame after the hit, as the game shipped |
| `fix_sound_menu` | yes | Original bug fix (on by default, 2026-12-15): Sound Settings keeps RESTORE DEFAULTS on screen while a volume slider is open (STEREO). Off: as the game shipped |
| `invert_y`, `friendly_fire`, `invincible`, `infinite_lives`, `infinite_ammo`, `all_craft`, `skip_cutscenes` | no (read only) | The F1 menu's settings of the same names |

These are not the game's own options (cockpit view, rumble, ...): those are `settings.get_game`.

Mouse flying (F1 > Controls > MOUSE FLYING: mode Off / Stick / Move / Aim, sensitivity, Follow
strength 25-400 %; `settings.ini` keys `mouse_mode`, `mouse_follow`) is the player's own setting and
not readable from Lua yet.

---

## data: a mod's saved data

Each mod's own saved data, kept by Red Two, not in the game's memory card save. A mod can only see
its own: the file is picked from the mod that is running, never from a name the mod gives.

| Function | What it does |
|---|---|
| `data.get(key [, default])` | The saved value, or `default` (`nil` if none given) |
| `data.set(key, value)` | Saves it. `nil` removes the key. |
| `data.remove(key)` | Removes it |
| `data.keys()` | A list of the keys |
| `data.clear()` | Removes every key |
| `data.save()` | Writes the file now (it is otherwise written within a second) |
| `data.pilot.get` / `.set` / `.remove` / `.keys` / `.clear` | The same, but kept for each of the game's pilots (save slots): custom mission progress, a pilot's choices. An error when no pilot is chosen. |

```lua
local best = data.pilot.get("best_time", 0)
if time < best or best == 0 then data.pilot.set("best_time", time) end
data.set("settings", { difficulty = 2, show_timer = true, order = { 3, 1, 2 } })
```

What can be saved, so a broken or hostile mod can't harm the file or the game:

- Keys: 1–64 letters, digits, `_`, `-` or `.`. At most 256 keys.
- Values: `true`/`false`, numbers (not nan or inf), strings up to 4096 bytes, and tables of those:
  a list (`{1, 2, 3}`) or string keys, up to 8 tables deep and 256 entries each. Functions and
  other kinds are an error.
- A mod's whole file is at most 256 KiB.
- `get` gives a copy: changing a table it returned changes nothing until it is `set` again.

The files: `<user folder>\modsave\mods\<mod name>.json` (the folder `settings.ini` is in; a menus
file such as `menus/main` is `menus_main.json`). One file per mod, so a broken one can't touch the
others. Each is written to a `.tmp` file first and then put in place of the old one, so a crash
while saving keeps the last good file. A file that does not parse is renamed `.json.bad` and the
mod starts empty (the log says so). Deleting the file resets the mod.


### modfile: a JSON file in the mod's own folder

(2026-12-11, unbuilt; the Ship Editor's `ships.json`.) A file the mod ships and can also write, as opposed to `storage`
(the player's saved data, in the user folder). Only the running mod's own folder, only `<name>.json` with `name` 1-32
letters, digits, `_` or `-` (not `mod`: mod.json is the loader's); the same values and limits as `storage`.

| Function | What it does |
|---|---|
| `data.read_file(name)` | The table in `<mod folder>\<name>.json`, or `nil, why` (none, over 256 KiB, not JSON) |
| `data.write_file(name, table)` | Writes it (2-space indents, through a `.tmp` file swapped in), and the same file in the source tree's copy of the mod when there is one (`C:\RedTwo\ModdedAPI\mods\<mod>` while the game runs from `build\windows\mods`). `true`, or `false, why`. The log says each file written |

---

## Mod settings (mod.json "settings", the launcher's Mod settings window, settings.*)

A mod can have settings that players change without touching its files. In the launcher (and the in-game F1 menu), go to MODS, select the mod in the MODS INSTALLED list, then pick the **Mod settings** row under the list. A window opens with one row per setting. Changes save as soon as you make them. B / Esc or BACK TO MODS returns to the list, and **Reset to defaults** (press it twice) puts every setting back.

### Declaring settings in mod.json

```json
{
  "id": "wingman_command",
  "name": "Wingman commands",
  "settings": [
    { "type": "heading", "label": "Targets" },
    { "key": "targets", "label": "Attack targets", "type": "choice", "default": "any",
      "choices": [ { "value": "any",   "label": "Any enemy object" },
                   { "value": "craft", "label": "Only craft and walkers" } ],
      "help": "What the mouse attack command can lock on to." },
    { "key": "range", "label": "Lock range", "type": "number", "min": 500, "max": 5000, "step": 250,
      "default": 2500, "unit": "m" },
    { "key": "lock_icon", "label": "Lock icon", "type": "bool", "default": true },
    { "key": "callsign", "label": "Callsign", "type": "text", "default": "", "max_length": 32, "live": false }
  ]
}
```

| field | meaning |
|---|---|
| `type` | `bool` (ON/OFF), `choice` (one of `choices`), `number` (`min`, `max`, `step`; optional `unit`, `decimals` 0-3), `text` (one line, `max_length` up to 256), `heading` (a heading row, only `label`) |
| `key` | letters, digits and `_`, at most 64 characters, unique within the mod (not used for headings) |
| `label` | the row's name (defaults to the key) |
| `help` | the footer text when the row is selected |
| `default` | must fit the entry. If missing: false, the first choice, `min`, or "" |
| `choices` | `{ "value": ..., "label": "..." }` entries, or plain strings or numbers (then the value is the label) |
| `live` | default `true`: the mod hears about changes at once (`config_changed`). `false`: the mod keeps the value it read until the mods reload |

A mod can have at most 64 settings. If an entry has a mistake, it is left out and the other settings still work. The settings window lists anything left out and why, and the session log has it too (tag `mods`). A number is always clamped to min/max and snapped to a step. If a saved value no longer fits (for example a choice was removed in a mod update), the default is used.

**Where values are saved:** `<user folder>\mod_settings\<mod folder>.json`. Only values that differ from the defaults are written. Deleting the file resets the mod. You can also edit the file by hand: a running mod picks up the change in about two seconds.

### Reading settings in Lua

Each mod only sees its own settings. The game works out which mod is calling, so a mod can't read another mod's settings.

```lua
local targets = settings.get("targets")      -- "any" or "craft"
local all = settings.all()                    -- { targets = "any", range = 2500, lock_icon = true, callsign = "" }

events.on("config_changed", function(key, value, old)
    log(key .. " changed from " .. tostring(old) .. " to " .. tostring(value))
end)
```

| function | does |
|---|---|
| `settings.get(key)` | The value the player chose, otherwise the mod.json default. An unknown key is an error. |
| `settings.all()` | A `{key = value}` table of every setting. It builds a new table each call: read it once at load and again on `config_changed`, not every frame. |
| `settings.set(key, value)` | Changes a setting the same way the window does (checked, then saved). Returns `true`, or `false, why`. The mod doesn't get a `config_changed` event for its own change. |
| `settings.reset()` | Puts every setting back to its default. |
| `settings.list()` | The entries, for building a settings screen in Lua: `{type, key, label, help, default, value, live, choices = {{value, label}}, min, max, step, unit, max_length}`. |
| `events.on("config_changed", fn(key, value, old))` | A `live` setting of this mod changed: in the F1 menu's MODS page, by hand in its file, or by `settings.reset`. |

Settings with `"live": false` keep the value the mod first read, until RELOAD MODS, Ctrl+R in the menus, or the next launch. Use this for settings the mod only reads once when it loads.

A `.r2mod` package needs nothing extra: the settings are part of its mod.json, and the player's values stay in the user folder even when the package is updated.

## events

### events.on(name, function)

Runs a function when something happens.

| Event | Arguments | When |
|---|---|---|
| `"menu.enter"` | `screen` (number), `lua_screen` (name or `nil`) | Each time a menu screen opens |
| `"mission_start"` | `level` (number) | The player's craft appears (a mission or its next part starts) |
| `"mission_end"` | none | The player's craft is gone (the mission or its part ended) |
| `"state_loaded"` | none | A save state was just loaded (next frame). The game's objects are the saved moment's: handles your mod kept may be gone, so look your objects up again (`world.spawned()`); your Lua variables are NOT rewound |
| `"craft_swapped"` | `old`, `new` (craft ids such as `"speeder"`, `"xwing"`) | A swap finished: you fly the new craft |
| `"swap_failed"` | `craft` (id), `why` (text) | A swap asked for did not happen |
| `"wingmen_swapped"` | `craft` (id, or `nil` when they kept theirs), `n` (wingmen changed) | After `player.swap_wingmen` or a swap with `wingmen = "match"` / a craft id |
| `"pause_open"` | none | The pause menu opens (START in a mission) |
| `"pause_close"` | none | The pause menu has closed (CONTINUE, or the mission is left) |
| `"pause_quit"` | none | YES on the pause menu's abort page (2026-12-16). A handler that returns `true` takes the quit over: the menu closes as with CONTINUE and the game does not quit (the mod ends the mission its own way, e.g. `level.lose{...}`). Without one, the game quits as usual |
| `"level_start"` | `level` (table, as in `level.list`) | A custom level has started: in edit mode with no craft yet, in play mode flying at its start (custom levels) |
| `"level_end"` | `id` (text) | A custom level was left |
| `"level_play"` | `id` (text) | `level.play()` made or respawned your craft (custom levels, edit and play) |
| `"level_stop"` | `id` (text) | `level.stop()` removed your craft |
| `"player_hit"`, `"player_died"`, `"player_respawn"`, `"player_state"`, `"lives_changed"`, `"object_destroyed"`, `"wingman_hit"`, `"wingman_died"`, `"object_hit"`, `"weapon_fire"` | see [Player and mission data](#player-and-mission-data) | In a mission |
| `"mission_pick"` | `level` (number) | A mission picture was picked on the game's mission select while a mod has added a play mode (see [Play modes](#play-modes-on-the-mission-select)) |
| `"pickup"` | `handle`, `object` | The player flew through a pickup cone made with `world.spawn` (see [Pickups](#pickups)) |
| `"trigger"` | `name`, `"enter"` / `"leave"` | The player flew into or out of a trigger zone (see [Trigger zones](#trigger-zones)) |
| `"bolt_end"` | `e` (table: `x`, `y`, `z`, `dx`, `dy`, `dz`, `how`, `owner`, `object`, `player`, `ion`) | A laser bolt ran out of range or hit something (see [Laser bolt ends](#laser-bolt-ends)) |
| `"atat_fell"` | `e` (table: `handle`, `style`, `cause`) | An AT-AT started to fall: the tow cable, `StandingDamage` or `world.atat_fall` (see [AT-ATs](#at-ats)) |
| `"atat_down"` | `e` (table: `handle`) | A fallen AT-AT's fall clip finished: it can be hurt now (see [AT-ATs](#at-ats)) |
| `"update"` | `dt`, `real_dt` (seconds) | Every frame, in the menus and in a mission (see [Every frame and timers](#every-frame-and-timers)) |

```lua
events.on("menu.enter", function(screen, lua_screen)
    print("screen " .. screen)
end)
```

---

## cheats

Cheats are switches in the engine. A mod names a cheat and gives a value; the engine checks the
name, clamps the value and does the work in its own hooks, so a mod never touches memory. Values
last until Red Two closes (nothing is saved unless a mod saves it with [data](#data-a-mods-saved-data)). The
code is `src/runtime/cheats.cpp` and `src/runtime/lua_cheats.cpp`. In a mission the sample mod's
panel (Left Ctrl + K) switches them; the F1 menu keeps only its own cheat settings.

| Function | What it does |
|---|---|
| `cheats.list()` | Every cheat: `{ { name, label, help, kind, available, value, min, max, step, default }, ... }` (`min`..`default` only for numbers) |
| `cheats.info(name)` | One of those tables |
| `cheats.get(name)` | A toggle's `true`/`false`, a number's value, `nil` for an action |
| `cheats.set(name, value)` | Sets a toggle (`true`/`false`) or a number (clamped to its range and step). Returns `false` for a cheat that is not built yet. |
| `cheats.toggle(name)` | Flips a toggle and returns the new value |
| `cheats.run(name)` | Does an action. Only in a mission (a mod's binding or window there): elsewhere it shows ONLY IN A MISSION and returns `false`. |
| `cheats.reset()` | Every toggle and number back to normal |
| `cheats.summary()` | `"Game speed x2, Invincibility"`: what is on (`""` when nothing is) |

An unknown name is an error that lists the names.

| Name | Kind | Range | What it does |
|---|---|---|---|
| `game_speed` | number | 0.25–4, step 0.25 | The whole mission runs this many times as fast (2 = double speed). Missions only. It multiplies with a mod's `game.get_speed` and `game.set_hold`: use `game.get_speed` for a mod's own slow motion, this for the player's cheat. |
| `ship_speed` | number | 0.5–4, step 0.25 | Your craft's brake, cruise and middle speeds, times this |
| `player_damage` | number | 1–10, step 0.5 | Your lasers, the B-wing's charged shot and secondary weapons, times this |
| `enemy_damage` | number | 0–10, step 0.25 | Hits on your craft (shots and crashes), times this; 0 = no damage |
| `rapid_fire` | number | 1–4, step 0.5 | Your lasers refire this many times faster |
| `enemy_health` | number | 0.25–4, step 0.25 | Original missions only (never custom levels or the level editor): every enemy (imperial side) starts with this many times its health: the level's own value, or its stat file's, multiplied a frame after it is made (enemies made from then on; one already hit keeps its health). Added 2026-12-05 for Rogue Elites, 🟡 untested |
| `enemy_spawns` | number | 1–3, step 1 | Original missions only: each enemy fighter the mission makes (TIE fighter, interceptor, bomber) comes with `n - 1` twins beside it (30 units to its right, then left), each a `world.spawn` flight group of one: it circles there and breaks off to chase you (a lone copy floated still). No path, script id or death script, so mission goals never count them. Not Vader's TIE, cloud cars, shuttles, landers or capital ships. At most 150 twins a mission. Added 2026-12-05 for Rogue Elites, 🟡 untested |
| `invincible`, `infinite_lives`, `infinite_ammo`, `perfect_stats`, `all_craft` | toggle | | The F1 cheats of the same names. On when the F1 setting or the cheat is on, so `cheats.set(name, false)` can't turn off what the player set in F1. |
| `no_overheat` | toggle | | The laser charge stays full, so every press fires the full shot (the game has no real overheat) |
| `infinite_boost` | toggle | | A-wing, snowspeeder and T-16: the boost lasts while the boost button is held and is ready again once let go (no 15 s wait). The X-wing, B-wing and Rudi boost as long as their wings are closed anyway. |
| `friendly_fire` | toggle | | Your shots also damage your own side (wingmen, transports, allied buildings); allied kills count as friendlies lost. Replaces the old F1 setting, whose saved value is the start value. |
| `enemy_fire_fighters`, `enemy_fire_turrets`, `enemy_fire_capital`, `enemy_fire_walkers` | number | 0.25–4, step 0.25 | Enemy guns fire this many times as fast, per group: TIEs and other enemy craft; turrets, towers, gun placements and troopers; Star Destroyer and other capital ship guns; AT-AT / AT-ST / AT-PT. Only the player's enemies. |
| `no_bounds` | toggle | | No autopilot turn back at the edge of the level: fly as far as you like. A turn already under way when it is switched on finishes first. The ground levels' flight ceiling is separate and stays. |
| `free_cam` | toggle | | The free camera (same as Ctrl+E; see [Camera](#camera)). Only in a mission. |
| `skip_cutscene` | action | | Ends the cutscene playing now, the game's own way |
| `next_cutscene` | action | | Moves the mission on to its next cutscene |
| `next_objective` | action | | Fires the mission's next story trigger |
| `win` | action | | Fires the mission's own win trigger |

```lua
cheats.set("game_speed", 2)
cheats.set("enemy_damage", 0.5)
if cheats.get("free_cam") then print("free cam is on") end
menu.passcode("IMMORTAL", function() cheats.toggle("invincible") end)
```

The sample mod `mods\cheats` adds CHEATS to the main menu (two pages of rows) and passcodes:
FASTGAME, SPEEDY, BIGGUNS, OUCH, RAPID, IMMORTAL, COOLGUNS (no overheat), NITRO (infinite boost), NOCHEATS (all off) and CHEATS (opens the
screen). Its REMEMBER row saves the cheats in its storage and turns them on at the next start. In a
mission, Left Ctrl + K (Back + right stick click) opens its cheats panel (`ui.window` with `input = "mouse"`,
the game slowed with `game.get_speed` while it shows; a game speed picked there is set when it closes).

## Sequences (custom missions in parts)

(2026-12-19, dark UI plan step 6, unbuilt: normal rebuild; Lua Ctrl+R.) A custom mission can be split into numbered
**sequences**, like the real missions' parts (l01_01, l01_02 ...). Each has its own placed objects, its own objectives
and an optional cutscene at its start and end. Kept in level.json `editor_data` `"sequences"` (`require("core.sequences")`,
leveleditor\_lib\sequences.lua; 4096 bytes), one line each: `seq=2;name=FAR FLEET;start=3;finish=4` (cutscene numbers,
0 / left out = none; sequence 1 starts with the level's own start cutscenes) and `obj=12;in=1,2;keep=1` (placed object 12
is in sequences 1 and 2 and keeps its state from one to the next; no line = in every sequence, made again as placed).
An object in 2 or more sequences has a spot of its own in each once it is moved while one of them shows (or CARRY TO
SEQUENCE n): `"seq_spots_<n>"`, `id=x,y,z,r1..r9` a line; where it wasn't moved it stays put (2026-12-22).
Trigger zones (`"seq_zones"`, `zone=<name>;in=1,2` a line) and the level's spline paths (`"seq_paths"`, `path=<name>;in=1,2`)
belong to sequences too; one with no line is in every sequence. The editor shows and lists only the shown
sequence's paths (PATHS > WORKS IN, 2026-12-22); in play a placed object rides its path only while a sequence of the path
runs, in the others it waits on its spot (`require("objectives").path_runs(name)`). `path.follow` works in any sequence.
The player starts sequence n (2 and up) at `"seq_start_<n>"`, `x,y,z,yaw` (PLAYER START pressed while it shows; 2026-12-22,
untested), and comes back there when shot down; with none they fly on from where they were.
The mission graph's timelines belong to sequences too (2026-12-22, untested; `cutscene.set_sequence`): MISSION START runs in
sequence 1 only, each later sequence has its own SEQ n START timeline (0 s: the player has control in it), and a WHEN
timeline made while 2 or more sequences exist runs in the shown one only (the graph's SEQ n ONLY / EVERY SEQ button; the
ones made before run in every sequence).
An objective's `seq` (core.objectives, default 1) says which sequence it belongs to. A level with no sequences is one
sequence: nothing changes.
`any=1` (2026-12-24): one of its primary objectives done is enough to win it (`Seq.isAny(d, n)`, `Seq.setAny(n, on)`; the ones left aren't
on the end screen; the mission graph's ON ALL OBJECTIVES DONE still waits for all).

| Function | Does |
| --- | --- |
| `S.load()` / `S.save(d)` | The data `{ seqs = { {name, start, finish}, ... }, objs = { [id] = { in = {[n] = true}, keep } } }` / writes it |
| `S.count([d])`, `S.name(d, n)` | How many sequences; sequence n's name (`"SEQUENCE n"` when none) |
| `S.isIn(d, id, n)`, `S.keeps(d, id)` | Is placed object `id` in sequence `n`; does it keep its state |
| `S.show(d, from, to, reset)` | The world as sequence `to`: the objects not in it put away (`world.stash`), the ones in it brought back; `reset`: the ones in both made again as placed unless they keep their state. Returns put away, brought back, made again |
| `S.loadSpots(n)` / `S.saveSpots(n, t)` | Sequence n's own spots, `{ [id] = { x, y, z, rows = {9} } }` |
| `S.loadStart(n)` / `S.saveStart(n, s)` | Sequence n's own player start, `{ x, y, z, yaw }` or `nil` (sequence 1: always `nil`, the level's start) |
| `S.graph(d, n)` | Tells the mission graph that sequence n shows / runs (`cutscene.set_sequence`) |
| `S.applySpots(d, n, editing [, done])` | Puts its objects on them: `editing` as an editor move, else for a play (a flight group with its fighters). `done`: a table of the ids put so far, each put once. Returns put, not there |

**Level editor**: the play bar's **SEQ** button (SEQ 1 with one sequence) opens a list: each sequence (the world shows
only its objects; the others are put away, SAVE still keeps them), **+ ADD SEQUENCE**, **SETTINGS** (the SEQUENCE panel,
also LEVEL > SEQUENCES: NAME, START CUTSCENE, END CUTSCENE (click: the next cutscene), OBJECTIVES n, OBJECTS ONLY IN IT,
DELETE SEQUENCE: its own objects and objectives go to the one before). An object placed (or pasted) while a sequence
shows is in that one only (undo.lua tells sequences.lua). Right-click > **SEQUENCES >** (2 or more): a tick per sequence,
ALL SEQUENCES, KEEPS ITS STATE (a multi-selection: all of them). OBJECTIVES & MEDALS: each objective's SEQUENCE row,
the list shows S1 / S2 before the names; a new objective goes to the sequence shown. editor_data `"seq_view"`: the
sequence shown, where every play from the editor starts (PLAY, TEST FLIGHT, Left Ctrl+B, REAL PLAY; REAL PLAY of SEQ 2 and
up begins with its START CUTSCENE at its own player start). A mission played from the menus starts at 1.
**Keypad Enter** while playing from the editor ends the running sequence as won and goes on to the next (its END CUTSCENE,
the next one's START CUTSCENE; the last one: the test is won, its stats not kept for AUTO-FILL). MOD INPUTS changes the key.

**Runner** (leveleditor\scripts\objectives.lua): runs when the level has objectives or 2 or more sequences. Only the
running sequence's objectives are checked and on the pause screen; their time limits count from its start (the lose
rules' time limit from the mission's). Its primaries all done: its END CUTSCENE, then the next sequence's world
(`S.show(..., true)`), its START CUTSCENE, its objectives; the last one done = won. The end screen lists the objectives of
the sequences reached. `require("objectives").next_sequence()` ends the running one now; `.sequence()` -> n, count.
Logs: `objectives: sequence ...`, `spawn: sequences: ...`.
**Which units are destroyed** (2026-12-24, `leveleditor\scripts\unit_watch.lua`; objective cards and EVENT cards go by it):
`require("unit_watch")` `.state(id)` of a placed id is `"up"`, `"coming"` (not there yet, or put away with `world.stash`: neither
standing nor destroyed), `"down"` (it was there and is destroyed: gone for 0.5 s, or a wreck) or `"out"` (it doesn't come: not in
the level, or not made within 10 s); `.count(id)` -> standing, in all (a flight group's fighters); `.unit(id)` its
`world.spawned` entry; `.ships(id)` where its ships are now, `{ key, x, y, z }` each, and its handle (nil: not there); `.add(id)` looks at it from now on. A card leaves out targets that are `"out"` or in none but other sequences;
a DESTROY with none left is done, a PROTECT holds. SHOWS AFTER THE ONE BEFORE passes over a PROTECT with no time.

**WHEN cards on placed units** (2026-12-24; not seen in play yet). ENTER, TIMER and EVENT of the battle cards dropped on a placed
object: object script `{ name = "when", does = "appear" | "move", card = ",when=timer,time=30", passive = true }`. `card` is
`waves.whenText(w)`, read with `waves.readWhen(text, w)`: the WHEN part of a battle card's text (when, all, area, there, time, ons,
delay). `appear`: put away (`world.stash`) until its moment; `move`: rides its path at speed 0 until then. A train's card is
in editor_data `"train_when"` (`"<path>,when=...;..."`), always `move`. `require("core.unit_when")`: `read`, `write`, `train`, `setTrain`,
`renameTrain`, `all()` (every card, other sequences' too). Play: `scripts\unit_when.lua`, asked by `battle_when.lua` ten times a
second; its log lines start with `unit cards:`. `S.held[id]` (core.sequences): a held unit isn't brought in by `S.show`.
`require("objectives").arrived()`: a placed object came in late, it goes to its spot of the running sequence.

**THEN cards on placed units** (2026-12-24; not run in the game). The same script's `card` goes on with `waves.thensText(w)`, read with
`waves.readThens(text, w)`, also without a WHEN part: `then=<seconds>`, `thendone`, `thenevent` ... as on a battle card, and
`thendoes=stop|go|hold|fire|player|leave` (`n.does`, `waves.DOES`) and `thentid=<placed id>` (`n.order = "target"`: it attacks that). Up to four, `then2=` ...
Editor: `unit_cards.lua` `can(z)`, `cant(z, does)`: what a unit can do, and why not. Play: `scripts\unit_orders.lua` (`give`, `look`, `hold`);
`battle_events.lua` `due(w, i, at, dt)`: is the moment of THEN `i` here (battle cards ask it too). `unit_watch.lua` `leave(id)`, state `"left"`: gone
from the battle, not destroyed; `count` keeps what stood. Goals: a DESTROY on it fails, a DESTROY COUNT once too few are left, PROTECT and MUST SURVIVE hold.

**HEAL** (2026-12-24; not run in the game). `thendoes=heal` with `thenshare=<percent>` (`n.share`, 100): the unit, its parts and hard points, a
flight group's fighters: what still stands gets its health back up to that share of `world.get_max_health`, never less than it has. For the player:
a clip `heal:<moment>:<percent>` on a battle card or a card on its own (`w.clips`, `scripts\battle_clips.lua`).

**LOCKED** (2026-12-24; not run in the game). The same script's `card` ends with `waves.lockText(w)`, read with `waves.readLock(text, w)`: `lock=1`,
`lockpart=bridge|shields|ions|guns` (only those parts, `core.destroy`'s names; none: all of it), `lockany=1` (the first line is enough; none: all),
and what must happen first as an EVENT's: `lockunit`, `lockhit`, `lockcard`, `lockgoal` or `lockons`. `w.lock = { part, all, ons, delay = 0 }`; no
line: locked for the whole play. A line to a part (EVENT and THEN cards too): `u:<placed id>:x<part>` (`l.part`): the unit has none of that kind left; the id 0
is the card's own unit (`l.own`), so a copy waits for its own parts. `waves.events(w)`: everything of `w` that has `ons`.
Play: `scripts\unit_lock.lua`, ten times a second: `world.set_invulnerable`, and `world.set_min_health` at the health it has for the classes
that don't go through ObjectDamage (turrets, the Hoth cannon); a MUST SURVIVE's floor is given back. `unit_orders.lua` `bodiesOf(c, part)`: the
handles a unit is made of. Scripted kills (`world.destroy`, DESTROY OBJECTS) and the tow cable go through.

## Objective cards (the level editor's CARDS panel)

(2026-12-19, dark UI plan step 7; reworked the same day: "def need that drag n drop ... actual mini cards with
symbols. A panel on the left, single row going vertical ... The same card (but smaller) is placed above the unit".
Normal rebuild for the engine parts below, untested.) The top bar's **OBJECTIVES** (level edit, not on challenge maps;
hover opens it like the others) opens the **CARDS** panel (`leveleditor\level_editor\cards.lua`, dark, left): one column
of card rows, each a card picture and its name. **GOALS**: DESTROY, DESTROY COUNT, PROTECT, REACH, SURVIVE; **FAIL IF**
(red): MUST SURVIVE, STAY INSIDE, TIME LIMIT, KEEP OUT (2026-12-23); then the shown sequence's cards (their picture, number or `x10` on its
foot, `>` = shows after the one before; red = fail card, grey = bonus; ALL SEQUENCES red cards in every sequence).
**Drag** a type out of the panel and let go on a unit or a flight group (its blue arrow): the card goes onto it
(`camera.pick_at` under the pointer: what a click there would pick; a flight group stands for its fighters). **While
it is carried** the card shows, lit with `+`, over the unit under the pointer; with **Shift** held a circle (a fifth of
the camera's distance to it wide, 150-6000) goes round the pointer on the height of the unit nearest the pointer and
every placed unit / flight group inside it (flat distance) shows the card; letting go puts the card on what is shown
(one card, all those targets). DESTROY COUNT is on its targets too (2026-12-19: one card on one object, not the
whole kind): n = how many crafts they are (a flight group's each one), done when n of them are down (HOW MANY lower =
fewer needed); an older count card with no targets still counts kills of a kind / side. REACH / STAY INSIDE dropped anywhere: the
selected trigger zone, else a new zone (on the height grid under the pointer when GRID is on, else ahead of the camera).
SURVIVE (2:00) / TIME LIMIT (5:00): anywhere. A **click** on a type still works: with units selected the card goes onto
them, else the next click on a unit takes it (right click cancels). A new card is PRIMARY, in the sequence shown, and
after the first goal card there SHOWS AFTER THE ONE BEFORE; the panel stays open for the next drop. A card row's click
opens its **CARD** panel (dark): BACK, NAME, ON: (PUT ON THE SELECTED), HOW MANY / WHAT / PUT ON THE SELECTED'S KIND
(count), ZONE / NEW ZONE AHEAD OF THE CAMERA, SURVIVE FOR / FAILS AFTER, ALLOWED LOSSES (protect); RULES: BONUS, SHOWS
AFTER THE ONE BEFORE, TIME LIMIT (goals) or ALL SEQUENCES (red); FAIL WORDS; MOVE EARLIER / LATER (within its
sequence); ALL SETTINGS (that objective in OBJECTIVES & MEDALS); REMOVE CARD. **Mini cards**: the same card, small,
standing over each target in level edit (`camera.marks` with `card`, gathered in obj_scripts.lua), over every placed
target of a DESTROY COUNT (one with no targets: every placed unit / group of its kind), over a zone's top. The runner's
big centre texts (OBJECTIVE COMPLETE, NEW OBJECTIVE, RETURN TO THE AREA, MISSION COMPLETE / FAILED) are off (no
announcement text; `ANNOUNCE = false` in the runner); the pause screen and the end screen say it.

**Losses (2026-12-23).** A PROTECT card shows FAILS AT n OF m LOST (ALLOWED LOSSES + 1; ALLOWED LOSSES = one less than there
are: it fails with the last one). A primary PROTECT may have a FAIL CUTSCENE: once its next loss fails the mission, the ships
left get MUST SURVIVE's health floor, so the one that fails it is still there for the cutscene, and it plays the part of the
ship the cutscene was made with (`cutscene.play`'s `stand_in`). With no FAIL CUTSCENE it blows up as before. Two shot down in
the same quarter second can still both die. **OBJECTIVE LOST**: in the MISSION node graph, right-click the canvas or an
OBJECTIVES box > ADD EVENT > OBJECTIVE LOST > (the card) > 1, 2, 3 ... LOST > PLAY VOICE LINE / PLAY SOUND / PLAY CUTSCENE /
OPEN ITS TIMELINE; an OBJECTIVE LOST (n) box under OBJECTIVES has one output a number (PROTECT and MUST SURVIVE cards).
The node graph's menus are generic: `flow_set`'s `menu`, and a box's `menu` (flow_graph.h).

**FAIL CUTSCENE by enemy (2026-12-23).** Under a card's FAIL CUTSCENE, + OTHER CUTSCENE BY ENEMY adds IF A TIE BOMBER IS FLYING /
PLAY: (cutscene), at most four pairs. When the card fails, the first pair with a living, shown craft of that class in the air
plays; with none of them there FAIL CUTSCENE itself does (NONE: no cutscene). The card's field `alt`, `"38:5/37:6"` = craft
class:cutscene; `core.objectives` `alts(card)`, `altText(list)`, `failScene(card, flying)`, `anyFailScene(card)`. A cutscene that
plays this way should hold craft of its own (SPAWN + MOVE), since the real ones may be anywhere.

Engine parts (2026-12-19): `src\runtime\card_icons.h` draws the cards (ImGui shapes, no textures: destroy crosshair,
count crosshair, protect shield, must filled shield with !, reach flag, survive heart, inside dashed box round a dot,
timelimit clock, keepout a no-entry sign: 2026-12-23).

| Call / field | Does |
| --- | --- |
| `ui.window` item `icon = "destroy"` (+ `icon_color` `"#rrggbb"`, `icon_caption` up to 12 chars) | A card picture at the row's left, the text after it; a window with icon rows has taller rows. A `drop` row carries its card while dragged |
| `camera.marks` entry `card = "destroy"` (+ `caption`) | A small card standing on the point (a short stem down to it) instead of the dot, in `color`; `text` beside it |
| `ui.carrying()` | `index, over_window`: the open window's drop row (its item number) being dragged now and whether the pointer is back over the window; `nil` when none (menu.cpp sets it each frame of the drag) |
| `camera.pointer_ray()` | `{x, y, z, dx, dy, dz}`: the free camera's eye and the mouse pointer's direction (unit length), or `nil` (free camera off / not drawn yet) |
| `camera.mark_held()` | The key of the card (`camera.marks` `card` + `key`) the left button went down on, until it is let go, else `nil`: a card dragged in the world (its owner moves it with `camera.pointer_ray` and gives its marks again). Added 2026-12-23, a real drag untested |
| card pictures (2026-12-23) | `wave_start`, `wave_end`, `weather`, `voice`, `sound`, `music`, `text`: for `camera.marks` `card` and a `ui.window` row's `icon` |
| `camera.marks` entry `ring = r` | A flat circle of radius `r` (world units) round the point, on its height, instead of the dot |
| `camera.marks` card: `image = "images/x.png"` | (2026-12-24, normal rebuild, not run) A picture of the mod's own (as `ui.tray`'s: white on transparent, 360 x 500, drawn in `color`) instead of the symbol. With it: `dots` 1-12 (along its foot), `dx`, `dy` (moved on the screen, GUI pixels, + right / down: small cards in front of a big one), `stem = false` (no line down to the point), `hint` (text over the card while the pointer is on it), `wheel = true` (below). Marks drawn later are on top |
| `camera.marks` line: `dotted = true`; dot: `pulse = true` | (2026-12-24, not run) The line is drawn as dots. The dot is a small ball with two rings going out from it every 2.5 s (it takes no clicks). In a hangar bay they are a plain line and dot |
| `camera.mark_wheel()` | (2026-12-24, not run) `key, notches`: the mouse wheel turned over a card mark that has `wheel = true`, since the last call (+ up), else `nil`. The camera doesn't zoom then |
| `camera.pick_at(x, y)` / `camera.picked()` | Asks what object the level editor's click would pick at `x, y` (fractions of the screen, `ui.pointer`'s): worked out in the free camera's next frame (edit_tools.cpp). `picked()`: `nil` waiting, `false` nothing there (or never asked), else the object's address (as `camera.get_selected`) |

Data (core.objectives, same `"objectives"` editor_data, 24 at most): new types `count` (`n`, `class` an objects id or 0 =
any of `side`), `must` (`targets`), `inside` (`zone`), `timelimit` (`secs`); new fields `losses` (protect), `after`
(1 = shows after the goal before it), `allseq` (red cards). `O.isRed(o)`, `O.RED`. The runner: hidden `after` cards are
not checked; when one shows its time counts from then (no announcement); DESTROY COUNT counts `object_destroyed` events
(its class, or `enemy` / the side) while it shows; DESTROY / PROTECT on a flock or flight group count its crafts
(`world.flock` count / alive); red cards fail the mission at once (MUST SURVIVE: a target down; STAY INSIDE: out of the
zone 5 s after being in it, `RETURN TO THE AREA`; TIME LIMIT: from the sequence's start, ALL SEQUENCES: the mission's),
are never goals, show on the pause screen as `MUST NOT FAIL: name` and not on the end screen.
**KEEP OUT** (2026-12-23, Hoth replica G7, BUGS 2.232): type `keepout`, `zone`, and `targets` (placed ids; a flight group:
each craft) or with none `side` (`enemy` default / `rebel` / `imperial`): one of them standing (not `down`) inside the
zone's box fails the mission at once ("The enemy got through"; stock Hoth's time limit: the AT-ATs reaching the shield
generator). Dropped like STAY INSIDE (on the selected zone, else a new one); its CARD panel adds KEEPS OUT: (click: the
next side; on objects: back to a side) and PUT ON THE SELECTED. Its mini card shows over the zone. Not yet: NOT BEFORE,
ACTIVE WHILE, MUST SURVIVE's
health floor (engine MinHealth), DESTROY PARTS' part checklist (OBJECTIVES & MEDALS' ADD SELECTED'S PARTS does it).

**Units that arrive, goals on battle cards** (2026-12-24, not run). REACH and STAY INSIDE may have `targets` (placed ids; REACH also `n`, 1
when not written): those have to get into the zone, not the player (`O.watches(o)`). REACH is done once `n` of their ships were in it, each
counted once; it fails once too few are left to make it, or none of them is in the level. One that hasn't come yet is neither there nor lost.
STAY INSIDE fails when one that was in it stands outside for 5 s. `require("arrivals")`: `look(c, ids, box)`, `need(c, n)`.
DESTROY, DESTROY COUNT, PROTECT and MUST SURVIVE take a stack of battle cards as a target: `"c:<its zone>"` beside placed ids
(`"c:battle_1/12"`); `O.entries(text)` -> `{ card }` or `{ id, part }` each, `O.entriesText(list)` back. Its ships all stand until they
came; what counts is `wave.get_killed`. Without an end (ENDLESS, a repeating TIMER) DESTROY COUNT and PROTECT count on and on, a DESTROY is done
once as many were shot down as the stack holds. Ships of a FLY BY that flew off (`wave.has_left(name)`) can't be destroyed any more: a
DESTROY or COUNT that still needs them fails. A stack whose card was deleted is left out. MUST SURVIVE has no health floor there.

## Object stats

Every object class has a JSON file of its numbers in `objects\` next to `red_two.exe` (in a dev build:
`build\windows\objects\`). These files are the game's defaults: the game uses them.
- `playercraft_*.json`: the 15 player crafts (speeds, health, handling, lasers, secondary weapon, hover and ceiling).
- `aicraft_*`, `capital_*`, `turret_*`, `ground_*`, `prop_*.json`: every AI class (TIE bomber, AT-ST, ...).
- `weapons\ai_laser_00.json` .. `ai_laser_25.json`: the AI gun types. Each is shared by every class that
  fires it (`UsedBy`, and a class file's `WeaponLaser` names its entry).
- `weapons\ai_missile_00.json`, `ai_missile_01.json`: the AI missile types (`Speed`, `Damage`, `HomingTurnRate`
  applied; the rest are guesses, not applied). The TIE fighter's file names its own in `WeaponMissile`.
- `weapons\laser_<craft>.json` and `weapons\secondary_<craft>.json` (added 2026-12-06): each player craft's
  lasers (or charged ion cannon) and its torpedoes / missiles / bombs. The craft file names them in
  `WeaponPrimary` / `WeaponSecondary` and keeps only the fields it overrides: the weapon file is the default, a
  craft (or a mod, a level, `stats.set`) may override any of its fields under the craft's own key
  (`WeaponPower`, `WeaponSecondaryAmmo`, ...). Point a craft at another craft's file to give it those numbers
  (the weapon type itself doesn't change yet).

Plan and every field: `API\research\object-json\OBJECT-JSON.md`.

**When.** The session's first level load reads the game's own values into `objects\_original\` (rewritten
every session, read only) and writes any default file that is missing. A file nobody edited is rewritten
with new fields; an edited file is never touched. Every level load then reads the files again and applies
them, so a file edited between missions counts at the next one.

**Layers** (later wins; a layer's file only needs the fields it changes):
game -> `objects\<id>.json` -> `<mod>\objects\<id>.json` (every enabled mod, loader order) ->
`<level>\objects\<id>.json` (the custom level's own folder, read while it loads; plus the level editor's unsaved
`stats.set_map` changes) -> `stats.set`. Map > user copy > engine defaults: a custom level's own files win, in that
level only. (2026-12-16: the level's folder was read only once the level ran, so a level's own files counted only
after `stats.reload`, and a map in `leveleditor\my_missions`, where the maps were then, was never found: BUGS-AND-FIXES 2.118.)
The cheats (ship speed, damage, rapid fire, enemy fire) scale on top.

The Lua table is `stats` (`objects` is already the class id constants table).

| Function | Returns / does |
|---|---|
| `stats.list()` | Every id, sorted: `{ "ai_laser_00", ..., "aicraft_tie_bomber", ..., "playercraft_xwing", ... }` |
| `stats.get(id [, field])` | The value in use (all layers). With a field, just that value. `nil` for an unknown id or field |
| `stats.live(id [, field])` | A player craft's values in the game right now (cheats included); `nil` outside a mission |
| `stats.default(id [, field])` | The file's value (`objects\<id>.json`) |
| `stats.original(id [, field])` | The game's own value (known after the session's first level load, else `nil`) |
| `stats.source(id, field)` | Where the value in use comes from: `"game"`, `"default"`, `"mod:<folder>"`, `"level:<id>"`, `"lua"`; a craft's weapon field from its weapon file adds the file, e.g. `"default (laser_xwing)"` |
| `stats.set(id, field, value)` / `stats.set(id, {field = value, ...})` | On top of every file. Returns `nil`, or an error text |
| `stats.reset([id [, field]])` | Drops `stats.set` values: all, one object's, or one field |
| `stats.reload()` | Reads the files again and applies them |
| `stats.folder()` | The objects folder's path |
| `stats.set_map(id, field, value)` / `stats.set_map(id, {field = value, ...})` | The level editor's change for the running custom level only (map > user copy > engine defaults). It counts at once (the level layer); `level.save` writes the changed fields into the level's own `objects\<id>.json` (weapon files and new files with a `Base` field: `objects\weapons\`), added to a file already there; leaving the level without saving drops them. A new id is allowed when the table has `Base` (MAKE NEW GUN's `gun_<id>` files). A `nil` value drops that field's unsaved change. Ids are file names (no `/ \ . :`). `true`, or `false, why`. 2026-12-16, tested in the background |
| `stats.get_map_edits()` | `{id = {field = value, ...}, ...}`: the running level's unsaved `stats.set_map` changes (`{}` after `level.save`). 2026-12-16 |

`stats.get_map_edits()` was `stats.map_edits()` in the testing build (renamed for the get_x rule).


When a change counts: player crafts at once (their config) and at every level load; AI lasers at the next
shot; AI health at the next spawn; AI fire rate at once. `stats.set` values last until Lua reloads (Ctrl+R),
so a mod sets them when it starts. Keys starting with `_` (notes, `_raw`) are left out of the tables.

```lua
print(stats.get("playercraft_xwing", "MaxSpeed"))      -- 197.4
stats.set("playercraft_xwing", "WeaponSecondaryAmmo", 12)
stats.set("aicraft_tie_bomber", { Health = 60, HealthOverrideLevels = true })   -- a hard mode
stats.set("ground_atst", "WeaponROFScale", 2)          -- AT-STs fire twice as fast
print(stats.source("playercraft_xwing", "WeaponSecondaryAmmo"))   -- lua
```

Player craft fields (all applied): `Health`, `MinSpeed`, `MaxSpeed`, `SpeedLimitA`, `TurnRate`,
`PitchRate`, `RollRate`, `BankLimit`, `WeaponROF` / `WeaponROFHeld` (shots per second), `WeaponPower` /
`WeaponPowerUpgraded` (damage of a full shot), `LaserSpeed`, `LaserWidth`, `LaserLength`,
`WeaponSecondaryAmmo`, `WeaponSecondarySpeed`, `WeaponSecondaryDamage`, `WeaponSecondaryVolley`,
`LockOnRange`, `GroundHover` (any craft can hug the ground), `GroundHoverHeight`, `FlightCeilingHeight`,
`FlightCeilingFade`, `FlightCeilingBonus`, and `FlightCeiling` (a number: the snowspeeder's ceiling).
`BoostMultiplier` works on the snowspeeder and its variants (2026-12-22; see [Craft variants](#craft-variants)).
Read only for now: `Team`, `BoostType`, `BoostMultiplier` on the other crafts, `WeaponType`, and `FlightCeiling` on the other
crafts (`"level"`). `WeaponPrimary` / `WeaponSecondary` name the weapon files the weapon fields come from
(`"none"`: the craft's own). `stats.get` on a craft shows its weapon fields under the craft's keys.

Weapon file fields. `laser_<craft>`: `Base` (`laser` / `ion_charged`, read only), `ROF`, `ROFHeld`, `Damage`,
`DamageUpgraded`, `LaserSpeed`, `LaserWidth`, `LaserLength`, the `LaserEnd*` fields, `LaserLooks` (optional,
player crafts: the bolt look per muzzle, `[top left, top right, bottom left, bottom right]` seen from behind; a 2-gun
craft uses the first two. An entry is one of the game's bolt textures, by number or name: 0 `"green"` (TIE), 1 `"red"`
(X-wing), 2 `"ion"` (blue), 3 `"pink"`, 4 `"pink_large"`; or any colour, `"#RRGGBB"` or `"white"`, `"blue"`, `"yellow"`,
`"orange"`, `"purple"`, `"cyan"`: a recoloured copy of the red bolt (up to 3 different colours over all crafts, a fourth is
drawn red). `[1, 2, 0, "#FFFFFF"]` gives the X-wing red, blue, green and white. Colours confirmed 2026-12-06); ion crafts (B-wing,
Y-wing, Skyhopper) also `ChargeTime`, `ChargeSpeedMin/Max`, `ChargeDamageMin/Max` and `ChargeAMin/Max`,
`ChargeBMin/Max` (meaning not known yet). `secondary_<craft>`: `Base` (read only; `?` = a guess), `Ammo`,
`Speed`, `Damage`, `Volley`, `LockOnRange`. A craft's key for each: `WeaponROF`, `WeaponROFHeld`, `WeaponPower`,
`WeaponPowerUpgraded`, the same name for the laser and charge fields, `WeaponSecondaryAmmo`,
`WeaponSecondarySpeed`, `WeaponSecondaryDamage`, `WeaponSecondaryVolley`, `LockOnRange`.

**Hardpoints** (player craft files, H1, added 2026-12-06, unbuilt): a gun point can fire another laser weapon file.
`"Hardpoints": [{ "Point": "gun:1", "Weapon": "laser_big" }]` (in `playercraft_<craft>.json`); `gun:0` - `gun:3` are
the craft's own muzzles: top left, top right, bottom left, bottom right seen from behind (a 2-gun craft: 0 and 1). The
point takes that file's `Damage` / `DamageUpgraded`, `LaserSpeed`, `LaserWidth`, `LaserLength` (speed cheats still
apply) and its `LaserLooks` (one entry is enough); points not named fire the craft's own weapon. Any file in
`objects\weapons\` (or a mod's) works, e.g. a copy of `laser_xwing.json` saved as `laser_big.json`. Not per point yet:
fire rate (`ROF`), `LaserEnd` effects. A bad Point or a missing file is skipped (logged). H1 confirmed 2026-12-06.

Extra points (H2, added 2026-12-06, unbuilt): `{ "Point": "node:12", "Weapon": "laser_big", "With": "gun:1",
"Offset": [right, up, forward] }` fires one more bolt from model node 12 every time gun:1 fires (`With` default
`gun:0`), aimed like the gun's shot; `"Point": "body"` is the craft's centre, so `"body"` + `Offset` puts a gun
anywhere. No `Weapon`: the craft's own. Up to 16 extra points. `stats.nodes()` lists the player craft's model nodes
and where they sit now: `{ {node = 1, x = right, y = up, z = forward}, ... }` (nil without a craft; read until the
first entry that isn't a node).

Secondary points (H4, added 2026-12-06, unbuilt, full rebuild): `"SecondaryHardpoints": [{ "Point": "body", "Offset":
[-2.5, 0, 1] }, { "Point": "body", "Offset": [2.5, 0, 1] }]` with `"SecondaryFire": "linked"` (every point launches each
shot; the extra ones cost no ammo) or `"alternate"` (each shot from the next point). Points as above (`node:N` / `body`
+ `Offset`). Covers torpedoes (dumb and locked), Vader's cluster missiles and (since C1) bombs.

Custom weapons C1 (added 2026-12-06, unbuilt, full rebuild): a weapon file's `"Fires"` (`"laser"`, `"ion"`,
`"proton"`, `"cluster"`, `"bomb"`; else its `Base` when that is exactly proton / cluster / bomb) says what it shoots. A
gun point (`Hardpoints`) with such a file launches a torpedo, a self-seeking cluster missile or a bomb from the gun
instead of a bolt, with the file's `Damage`, `Speed`, `BlastRadius` (bombs; 0 = the game's own) and `Cooldown` (s
between two, default 0.5; no ammo used); `"ion"` gives ion bolts. A `"Fires"` in a craft's WeaponSecondary file swaps its
own secondary launcher (e.g. X-wing torpedoes -> bombs). Works with `stats.set`, e.g.
`stats.set("secondary_xwing", "Fires", "cluster")`. OBJECT-JSON.md section 16.

Custom weapons C2 (added 2026-12-06, unbuilt): `"Count"` (1-16) and `"Spread"` (degrees) make each shot several, turned
at random off the aim (gun point files, the craft's WeaponPrimary file, its WeaponSecondary file). `"BlastRadius"` +
`"BlastDamage"` (default the Damage) give torpedoes and cluster missiles a blast where they end: everything in the
radius but the shooter takes the damage, falling off to 0 at the edge (bombs already have their own radius).
A gun point with `"Weapon": "none"` (or a file with `"Fires": "none"`) fires nothing: handy to test one gun at a time.

Ship Editor points (2026-12-15, the TIE interceptor variant): `{ "Point": "nodes:<name or tag>", "With": "gun:2" }` in a
craft file with `"Nodes": "0x25"` (a ship class) puts an extra point (H2) on that class's Ship Editor node of that name
(`nodes\class_25.json`, EXTRAS > SHIP EDITOR), or one on each node with that tag (`"nodes:gun"`), the node's place
as its Offset (plus the entry's own). Also in `SecondaryHardpoints`. The file is read at each level load and
`stats.reload()`: move a node in the Ship Editor, then reload.

LockOn primary (2026-12-15, the TIE bomber): a craft's WeaponPrimary file with `"LockOn": true` makes the fire button
Rebel Strike's hold-to-lock missiles (as the LockOn secondary: hold to lock up to `MaxLocks` targets, let go to fire,
a tap fires one that seeks; `LockOnRange`, `LockSound`, `VolleyPattern`, `AmmoRegen`). The fire button no longer reaches
the game (no lasers). The missiles go out as the LockOn secondary's (the player's proton torpedo launch: the file's
`Damage`, `Speed` (0: the torpedo's), `Model`, `Trail`, `TrailColor` (2026-12-17: `[r, g, b]` 0-255 or `"#RRGGBB"`, the smoke trail's colour), `TrailEffect`, `Pattern`, `BlastRadius`, `Effect`), from the
file's `Ammo` (-1 unlimited), filled for each new craft.

`"LockTargets"` (2026-12-15, any LockOn weapon file): `"fighters"` (the default, as Rebel Strike: enemy crafts and
starships) or `"all"` (every live enemy in range: ground units, turrets, buildings too).

Own secondary (2026-12-15, the TIE bomber): on a craft the game gives no secondary (cloud car, snowspeeder, Falcon gun
turret, TIE fighter), a WeaponSecondary file whose `Fires` is `"bomb"`, `"proton"` or `"cluster"` is launched from the
secondary button by AceLoader: one every `Cooldown` s while it is held (default 0.5), from `Ammo` (-1 unlimited; filled
for each new craft), with the file's `Damage` (0: the game's), `LaunchSound` (a sound file). That button no longer
reaches the game while it does. The game's HUD shows neither count: `player.get_weapon_ammo()`.

The imploder (added 2026-12-06, unbuilt): a weapon file with `"Implode": true` (a straight torpedo) flies `StopAfter` s
(or until it hits), hangs `HoldTime` s, explodes, then for `PullTime` s pulls every fighter (not capital ships, turrets,
ground units or the shooter) within `PullRadius` towards its centre at up to `PullSpeed`, destroying each one within
`KillRadius` (the kill is the shooter's). A caught TIE breaks apart, its pieces are held in the core, and at the end they
all fly out at `BurstSpeed` (default 260, 0: off; 2026-12-22). Example `objects\weapons\imploder.json`. Gun points and the WeaponSecondary file.

Effect files E1 (added 2026-12-06, unbuilt): a weapon file's `"Effect"` names the effect file
(`objects\effects\<name>.json`) played where its torpedo, missile or bomb ends (default `"blast"` with a BlastRadius;
`"none"` for none); the imploder's `"HoldEffect"`, `"ExplodeEffect"`, `"PullEffect"`, `"EndEffect"` (defaults
`imploder_hold` ...); `LaserEnd` can name one too. Default files are written when missing; edit or copy them.

```lua
stats.set("laser_xwing", "Damage", 25)                   -- every craft using laser_xwing
stats.set("playercraft_tie_fighter", "WeaponPrimary", "laser_vader_tie")   -- the TIE gets Vader's laser numbers
stats.set("ai_missile_01", "Damage", 50)                 -- TIE missiles hit softer
```

AI class fields: `Health` (`"level"` keeps the level's; a number is used in custom levels, or in every
level with `HealthOverrideLevels: true`), `HealthRandom` (adds 0..n), `WeaponROFScale` (fire rate
multiplier). Read only: `ClassId`, `Class`, `Name`, `WeaponLaser`. AI wingmen (`aicraft_xwing` etc., classes
0x77-0x7C) set 100 after the file's, and their file's `Health` now replaces it by the same rules (custom levels, or
`HealthOverrideLevels`), with the game's own full health for them to match. `ground_atat` has `FallenHealth`
(default 200, the game's): the health an AT-AT gets when the tow cable brings it down, or when it is placed fallen
(API 2.0 G13, 2026-12-11, unbuilt; FULL rebuild). Since 2026-12-13 also (lua_atat.cpp, API\research\atat\ATAT-FALL.md):
- `StandingDamage` (default `false`, the game's: a standing AT-AT only sparks): `true`, a standing AT-AT loses health
  from hits (lasers, missiles, bombs, `world.damage`; not ion). At 0 it does not die: it falls, as from the tow cable.
- `FallStyle` (default `"random"`, the game's pick): `"up"`, `"collapse"` or `"side"` for every fall (the tow cable's too).
- `FallenHitParts` (default `"head"`, the game's: a fallen AT-AT only takes damage on its three head parts): `"any"`,
  a hit anywhere (a splash too) counts, and it dies the game's way (explosions along its body, removed).
A splash or `world.damage` on a fallen AT-AT read address 0x5C in the game (no collision record): a crash here,
fixed by the same hook (BUGS-AND-FIXES 2.65).

AI laser fields (applied, for every class that shares the entry): `LaserWidth`, `LaserLength`,
`LaserSpeed`, `Damage`. Muzzle flash fields (added 2026-12-11, unbuilt; full rebuild), applied to each flash the gun
makes (AiLaserNozzleCreate 7FC6F7FC): `MuzzleFlashLook` (`"game"`: the look its gun class passes; 0-4 or `"green"`,
`"red"`, `"ion"`, `"pink"`, `"pink_large"`; `"none"`: no flash), `MuzzleFlashSize` (the game's: entry +16, 0.4 on most),
`MuzzleFlashOffset` (how far ahead of the muzzle, +20), `MuzzleFlashDrift` (+24, added to the offset as it follows the
gun), `MuzzleFlashTime` (seconds, the game's 0.15), and the bright blast sprite at the muzzle (LaserBlastAdd 7FC757FC, the
real one-frame flash): `MuzzleBlastLook` (`"game"`; 0 green, 1 red, 2 blue, 3 pink or their names; `"none"`) and
`MuzzleBlastSize` (times the gun's own, default 1). These replace the old guessed `Spread`, `FireInterval`, `Lead`
(they were the flash's size, offset and drift); an edited file keeps its old keys, which do nothing.

Laser bolt end fields (player crafts, AI laser files, AI classes): `LaserEnd`, `LaserEndScale`, `LaserEndOnHit`,
`LaserEndSound`, `LaserEndChance`; see [Laser bolt ends](#laser-bolt-ends).

### One object's stats, live (stats.object)

Added 2026-12-03 , 🟡 untested. One object, not its class: change this TIE fighter's health, side, fire rate or
laser damage and only it changes, at once, until the mission ends (a level load clears them). Code: `objects.cpp`.
Plan: `API\research\object-stats-editor\OBJECT-STATS-EDITOR.md`. `t` is a `world.spawn` handle or an object
(`camera.get_selected()`).

| Function | Returns / does |
|---|---|
| `stats.object(t)` | `{ object, handle, id, name, kind, class, rows, gun }`, or `nil, why`. `gun` (2026-12-16): the gun file it fires as (key `Gun`), `nil` none. `kind`: `"ai"` or `"player"` (your craft). `rows`: what can be changed, each `{ key, label, kind, value, default, step, min, max, choices, main, changed, unit, note }` (`kind` `"number"` or `"choice"` with `choices`; `main`: one of the few the `object_stats` mod shows; `default`: what it had / its class's). A flight group (class 0x87, 2026-12-05): its first member's rows, `name` "FLIGHT GROUP: n CLASS", `members` = n |
| `stats.set_object(t, key, value)` | `true`, or `false, why`. A flight group: the change goes to every member (`stats.reset_object` too) |
| `stats.reset_object(t [, key])` | Back to what it had (all, or one key) |

| Key | AI object | When |
|---|---|---|
| `Health` | its health now (obj+0xE4) | at once |
| `Team` | `"rebel"`, `"imperial"`, `"neutral"` (as `world.get_team`) | next frame |
| `WeaponROFScale` | its guns fire this many times as fast as the game's (its class's file scale is the default) | at once |
| `Volume` | (2026-12-08, unbuilt) how loud its 3D sounds are (engine, guns, explosions), 0..200 % (100: the game's); a custom level saves it with the object (`stats.volume`); a flight group controller's `volume` multiplies it. In a custom level, of many engine loops of one kind (every TIE's engine) only the 3 nearest the camera play, the others fade out over 0.3 s (picked 4 times a second; `sound_limit.cpp`) | at once (its next sound update) |
| `FireSound` | (2026-12-17) its AI guns' shot sound instead of the game's own: a game sound id (a number, or a hex string `"0x118"`), `"death_star_turret"` (the Death Star turrets' own shot sound: one of its 4 variations at random, as they play it, `DeathStarTurretShotSound?` 7FD51068; a single id can't give it: their shot is a table entry, not a sound id), a sound file's name (`objects\sounds\<name>.wav` next to red_two.exe, in a mod or in the custom level: played at the shot's muzzle, a skin's muzzle for a custom entity, at its `Volume`), or `"none"` / `false` for silent shots. Usually set in a gun file (`Gun`): `"FireSound": "my_cannon"`. Every sound the game plays while one of its guns fires is the shot's (the Hoth turret's: sound 378); the log says each swap (`shot sound 378 ... -> my_cannon`, the first 6) | at once |
| `Damage`, `LaserSpeed`, `LaserLength`, `LaserWidth` | its AI laser bolts (only its own: the class's entry is lent to it for each shot, AiLaserBoltFire 7FC6F0F0) | its next shot |
| `LaserLook` | its AI bolts' colour: 0 green, 1 red, 2 ion, 3 pink, 4 pink large (AiLaserBoltFire's r4; its fire sound stays its own). Added 2026-12-11 for Extra Guns' turrets, unbuilt. Its muzzle flash takes the same colour unless `MuzzleFlashLook` is set. 2026-12-16: also the names (`"green"`, `"ion"` ...), a colour (`"blue"`, `"white"`, `"yellow"`, `"orange"`, `"purple"`, `"cyan"`, `"#RRGGBB"`: one of the 3 custom bolt looks, shared with the crafts' `LaserLooks` colours; its flash and blast take the nearest game look) or `"game"` (its class's again); EDIT STATS row BOLT LOOK | its next shot |
| `Gun` | (2026-12-16) the name of a gun file (`objects\weapons\<id>.json`, the level's own first) whose fields are set on it: `LaserLook`, `FireSound`, `LaserWidth` / `LaserLength` / `LaserSpeed`, `Damage`, `WeaponROFScale`, the `Gun*` keys but `GunAmmo`, `MuzzleFlash*`, `MuzzleBlast*`. Kept through Play / Stop, saved with the placed object (`level.json` `"stats": {"gun": id}`) and set again when the level starts (after its `Weapon`). `""`: no file (its numbers stay). `stats.object(t).gun` names it. The level editor's MAKE NEW GUN makes and names these (`gun_<placed id>`) | at once |
| `MuzzleFlashLook` | its guns' muzzle flash colour: 0-4 as `LaserLook` (or the names), `"none"` / -1 for no flash (2026-12-11, unbuilt) | its next shot |
| `MuzzleBlastLook` | the bright blast sprite at its muzzle as it fires: 0 green, 1 red, 2 blue, 3 pink (or the names), `"none"` / -1; else it follows `LaserLook` (2026-12-11, unbuilt) | its next shot |
| `MuzzleBlastSize` | that blast's size, times its gun's own (its laser file's `MuzzleBlastSize` otherwise) | its next shot |
| `MuzzleFlashSize`, `MuzzleFlashTime` | its muzzle flash size and seconds (its laser file's `MuzzleFlashSize` / `MuzzleFlashTime` otherwise) | its next shot |
| `MissileSpeed`, `MissileDamage`, `MissileTurnRate` | its homing missiles (TIE fighters; HomingMissileLaunch 7FC71584): speed (world units a second), damage, homing turn rate (0: flies straight). Its class's `ai_missile_01` values otherwise (API 2.0 phase 2 G11, 2026-12-11, unbuilt). TIEs only fire them at some targets: `weapon.launch(h, "homing")` fires one on command | its next missile |
| `IonPoints` | its ion meter (ion damage it takes before it is stunned): set at once and again each time a stun refills it (API 2.0 G14, 2026-12-11, unbuilt) | `world.get_ion` |
| `IonStunTime` | how long an emptied ion meter stuns it: seconds above 0, or `"forever"` (stays disabled). Applied when an ion hit stuns it | its stun |
| `HideFromRadar` | (2026-12-23, confirmed) `true` / `"on"`: no blip on the player's radar, its parts' (a Star Destroyer's guns) neither; `false` / `"off"` gives them back. Only the blip: it still flies, fights, can be targeted and counts. EDIT STATS > HIDE FROM RADAR; saved with a placed object (`stats.hide_from_radar`) and kept through Play / Stop; a flight group: every member | next frame |
| `DeathStyle` | how it dies: `"game"` (its own way; AI fighters dive burning 2 times in 3, AT-STs explode 1 in 3), `"explode"` or `"crash"` (fighters dive burning, AT-STs' legs fall, capital ships go down as the `capital_crash` mod's, even with its "Crashes on" off). The level editor's EDIT STATS shows it as DEATH; kept through Play / Stop and saved with a custom level (`stats.death`). AI fighters (the killing hit's type, read by Damage 7FCDF6B0), AT-ST (its death roll), capital ships (Killed hook, `world.set_keep_on_death` rules). `world.destroy(h, mode)` still picks its own (API 2.0 G12, 2026-12-11, unbuilt) | its death |
| `BombSpeed`, `BombDamage`, `BombRadius` | its bombs (TIE bombers drop them on what is below: OBJtieBomber::FireBombs? 7FCF7E7C -> BombDrop 7FC73664, game's damage 100): speed, damage, blast radius (2026-12-11, unbuilt) | its next bomb |
| `Weapon` | (2026-12-16, 🟡 untested) the weapon file its AI guns fire: an id from `objects\weapons` (any loaded file: game, default, mods, custom level), or `"own"`. The file's `Base` (or `Fires`) picks the kind: `laser` = its bolts take the file's `LaserWidth` / `LaserLength` / `LaserSpeed` / `Damage` (the four laser keys above, still changeable after); `ion_charged`, `homing_rocket`, `proton`, `cluster`, `bomb` = every gun launches that as `weapon.set_gun_fire` does, with the file's `Damage` (an ion bolt: also its `LaserWidth` / `LaserLength` / `LaserSpeed`). `stats.object`'s row gives `labels` too ("ION: YWING": the kind and the file's `UsedBy`); files whose `UsedBy` is a bracketed guess (`(unknown)`, `(unused?)`) are left out of the row's choices (still settable by id). `"own"` = its own shot and laser numbers again. (2026-12-17) A missile / torpedo / bomb file's `Model` (+ `ModelScale`, `ModelRotate`, `Spin`, `Trail`, as on the player's weapons) is drawn on the AI gun's launches too, and its `Speed` (2026-12-17; 0 or left out: the kind's own, the TIE homing missile's 200) is the launch speed. (2026-12-17) `"Destroyable": true` (or `"yes"`) on a missile / torpedo / bomb file: its AI-gun launches can be **shot down** by laser bolts (anyone's but its shooter's: yours, wingmen's, other AIs'). `"MissileHealth"` = the bolt damage it takes (default 1: any bolt), `"HitRadius"` = the sphere around it bolts are tested against (default 6 world units), the file's `Effect` (default `"blast"`, `"none"` = nothing) plays where it goes. A shot-down missile does no damage. EDIT STATS lists such files as "... (DESTROYABLE)". Only AI-gun launches (this key, entity turrets' `Fire`, `weapon.set_gun_fire`), not your own secondary; a cluster missile's split missiles are not. Research `API\research\shootable-missiles\NOTES.md` (shoot_down.cpp). The level editor's EDIT STATS shows it as WEAPON (a list of the files an AI gun can fire); kept through Play / Stop and saved with a custom level (`stats.weapon`). Only objects with AI guns (`weapon.guns`); guns it gets later take it too | its next shot |
| `GunRange`, `GunCone`, `GunBurst`, `GunShotGap`, `GunBurstGap`, `GunRandom`, `GunAmmo`, `GunAimAssist`, `GunLead` | every AI gun it has, as `weapon.set_gun_stats(h, nil, {...})` sets them (same numbers and ranges: `range`, `cone` degrees, `burst` shots, `shot_gap` / `burst_gap` s, `random`, `ammo` -1 unlimited, `aim_assist` degrees, `lead` turrets only); a blockade runner's gun mounts too. EDIT STATS shows them (GUN RANGE, AIM CONE, BURST, SHOT GAP, BURST GAP, RANDOM WAIT, AMMO, AIM ASSIST, LEAD) with the first gun's numbers; kept through Play / Stop and saved with a custom level (`stats.guns = {range = 800, ...}`); `stats.reset_object` puts each gun's own numbers back. Guns it gets later take them too (API 2.5, 2026-12-12, unbuilt) | at once |

Your craft (`kind = "player"`): `Health` is its health now; every other key is a `playercraft_*` field (`MaxHealth` =
the file's `Health`) set for that craft as `stats.set` does (so it counts for that craft type, not only this one).
Full health and fire rate count from your next craft (respawn or swap). The cheats scale on top as usual.

Your guns' muzzle flash and power bar (API 2.0 phase 2, 2026-12-11; flash ✅ tested): keys in your playercraft file (`stats.set("playercraft_xwing", {...})`,
or `stats.set_object` on your craft, which sets that same layer), read on every shot:

| Key | What it does |
|---|---|
| `MuzzleBlastLook` | the bright blast sprite at the muzzle (LaserBlastAdd 7FC757FC): 0 green, 1 red, 2 blue, 3 pink (or the names), `"none"` / -1 for none. Default: the game's (your crafts pass 0) |
| `MuzzleBlastSize` | that blast's size, times the game's (0: none) |
| `MuzzleFlashLook` | the flash sprite on the gun (LaserImageCreate 7FC6F694): 0-4 as `LaserLook` (or the names), `"none"` / -1 for none |
| `MuzzleFlashSize`, `MuzzleFlashTime` | that flash's size (times the gun's own; 0: none) and seconds (the game's 0.15) |
| `LaserChargeRate` | how fast the laser power bar fills, times the game's (0.5 a second; 0: never, 2: twice as fast). See `player.get_laser_power` |

```lua
stats.set("playercraft_xwing", { MuzzleBlastLook = "red", MuzzleBlastSize = 1.5 })   -- a red, bigger blast
```

Not per object yet: the player's lasers per shot. AI flight speed: `world.set_speed_scale` ("Objects in combat").

**The stats panel** (`leveleditor\_lib\stats_panel.lua`, `require("core.stats_panel")`): the window both the level
editor's EDIT STATS (every row) and the `object_stats` mod (the `main` rows) use. `panel.open(t, { all = true, name =
"my_window", anchor = "left", on_close = fn })` (anchor default `"right"`; the level editor's is `"left"`, draggable), `panel.close()`, `panel.is_open()`, `panel.object()`. A number is a text field: click,
type, Enter. A choice: click for the next one. RESET ALL. It redraws twice a second (health going down), not while you type.

**The `object_stats` mod** (`mods\object_stats`, needs `freecam`): in any mission, free cam on (Left Ctrl+E), click an
object: EDIT STATS shows at the bottom right (or Left Ctrl+I, rebindable in Controls > MOD INPUTS). Stands aside in a
custom level's edit mode, where the level editor's EDIT STATS shows everything.

## Helpers

| Name | What it does |
|---|---|
| `print(...)`, `log(...)` | Write a line to `debug\lua.log` (and the session log), with the mod's name |
| `require("name")` | Loads `name.lua` from the mod's own folder (`"ui.list"` is `ui\list.lua`). Only letters, digits, `_` and dots: no paths. |
| `require("core.name")` | A shared library: `leveleditor\_lib\name.lua` next to red_two.exe (else in the user folder), code the built-in tools and mods both use. It runs as the requiring mod's own file (its windows, timers and log lines are that mod's; each mod gets its own copy). Today: `core.stats_panel`, `core.ship_damage` (2026-12-10: DAMAGED SHIP's settings -> `partsGone(handle, e)`, `fireSpots(handle, e)`, `FITS`), `core.object_scripts` (2026-12-09: the object scripts list, `of(s)`, `entry(s, id)`, `add` / `remove` / `change`, `wake(handle, "takeoff" / "land" / "toggle")` for a craft with LAND / TAKE OFF, `FLYERS`). Added 2026-12-03, untested |
| `load(text [, name [, env]])` | Compiles Lua text (never bytecode) into a function |
| `collectgarbage("count")` | How much memory Lua uses, in KiB |
| `mod.name` | The mod's folder name (`"menus/main"` for a menus file) |
| `mod.id`, `mod.title` | `mod.json`'s `id` (else the folder name) and `name` (else the folder name). Not set for a menus file. |
| `mod.version`, `mod.author` | `mod.json`'s, with `mod_defaults.json` filling what it leaves out (`"1.0.0"`, `"3DTwinkie"`); `""` when neither has it |
| `mod.game_version`, `mod.api_version` | The same, for `game_version` and `api_version` (`"1.4"`, `"1"`) |
| `mod.packaged`, `mod.package` | `true` and the `.r2mod`'s file name when the mod was installed from a package; `false` and `""` otherwise |
| `mod.map`, `mod.level` | `true` and the level's id when this is a custom level's own copy (its `mods\` folder); `false` and `nil` otherwise. 2026-12-22 |

## Constants

Names for the game's numbers, so a mod never needs a raw id (as `#define` names in C). The full
list of every name is **`CONSTANTS.md`** (next to this file).

```lua
music.play(music.BATTLE_OF_YAVIN_1)            -- not group 70, song 11
level.load(levels.BATTLE_OF_HOTH)         -- not 3
sfx.play(sound.MENU_BACK)                      -- not 0x1E2
if game.state() == game_state.PAUSED then ... end
if menu.current() == menu_state.OPTIONS then ... end
local ship = enemy_capital.STAR_DESTROYER       -- 0x28, for spawning (coming)
```

| Table | Also called | Its numbers | Taken by |
|---|---|---|---|
| `playable_crafts` | `crafts` | the player's crafts (craft index 0–14): `XWING`, `SNOWSPEEDER`, `MILLENNIUM_FALCON`... | the ship swap (`player.swap_craft`, coming) |
| `playercraft_state` | `craft_states` | the player craft's state 0–9: `FLYING`, `DOCKED`, `RESPAWN`, `LAND`... | `player.get_state` (coming) |
| `game_state` | | `PLAYING`, `LOADING_OR_CUTSCENE`, `PAUSED`, `FRONT_END` | [game.state()](#gamestate) |
| `menu_state` | | the front end's screens 0–37: `MAIN`, `OPTIONS`, `SELECT_MISSION`... | `menu.current()`, `menu.go` |
| `tech_upgrades` | | the 11 upgrades (pickup type 0–10): `ADVANCED_LASERS`, `ADVANCED_SHIELDS`... | [profile.upgrade](#profile) |
| `music` | | songs: `ROGUE_LEADER_TITLE`, `IMPERIAL_MARCH`... | [music.play](#music), a screen's `music` |
| `sound` | `sfx` | sounds 0–521: `MENU_SELECT`, `MENU_BACK`... | [sfx.play](#sfx) (also `sound.play`), an item's `sound` |
| `friendly_ships` | | Rebel fighters (object class ids): `AWING`, `BWING`, `YWING`... | spawning (coming) |
| `friendly_capital` | | Rebel capital ships: `HOME_ONE`, `REBEL_TRANSPORT`, `MON_CAL_CRUISER`... | spawning (coming) |
| `enemy_ships` | | Imperial fighters and shuttles: `TIE_FIGHTER`, `TIE_INTERCEPTOR`... | spawning (coming) |
| `enemy_capital` | | Imperial capital ships: `STAR_DESTROYER`, `IMPERIAL_TANKER` | spawning (coming) |
| `secondary_weapon` | | missiles and bombs (their class): `PROTON_TORPEDO`, `CLUSTER_MISSILE`, `BOMB`... | telling missiles apart (coming) |
| `objects` | | every object class (the four ship tables are parts of it) | spawning (coming) |
| `levels` | | levels 0–16: `TATOOINE_TRAINING` ... `VADERS_DEATH_STAR` | [level.load](#game) |

Each table also has `name(n)` and `label(n)`: `objects.name(0x77)` is `"XWING"`, `levels.label(3)` is
`"Battle of Hoth"` (nil when the number has no name), handy for showing a value.
`playable_crafts.lua_name(playable_crafts.YWING)` is `"ywing"`, the ship swap's own name for it.

The tables are read-only: `music.HYPERSPACE = 1` is an error, so one mod cannot change them for the
others. `pairs(levels)` lists the names (and the helper functions).

Where the names come from: the name files (`debug\names.txt`, `debug\sounds.txt`), the game's own class
names for objects nobody has named yet (`OBJstarDestroyer` is `STAR_DESTROYER`), and lists in the script.
A label with a `?` is a guess: most tech upgrade names are (only lasers and shields are confirmed).

Keeping them in sync: `python tools\gen_constants.py` writes `src\runtime\game_constants.h` (the same
names for C++: `r2const::enemy_ships::TIE_FIGHTER`, `r2const::PLAYERCRAFT_STATE_LAND` ...) and
`API\CONSTANTS.md`. Run it after naming something new, then rebuild. Renaming a line renames its
constant, so once mods use a name, keep it (or add the old name to `OVERRIDES` in the script).

---

## Numbers

### Screens

The ones `menu.go`, `go`, `parent` and `idle_go` take, by name or number:

| Name | Number | Screen |
|---|---|---|
| `main` | 4 | Main menu |
| `attract_demo` | 5 | The attract movie |
| `options` | 6 | Options |
| `rogue_leaders` | 7 | Rogue Leaders |
| `passcodes` | 8 | Passcodes |
| `game_settings` | 9 | Game Settings |
| `video_settings` | 11 | Video Settings |
| `sound_settings` | 15 | Sound Settings |
| `game_settings_defaults` | 10 | Game Settings' "restore defaults?" (opens over the screen) |
| `sound_settings_defaults` | 17 | Sound Settings' "restore defaults?" (opens over the screen) |
| `special_features` | 18 | Special Features |
| `teaser` | 19 | Teaser trailer |
| `artwork` | 20 | Art gallery |
| `save_select` | 23 | Save select |
| `select_mission` | 27 | Select Mission |
| `credits` | 35 | Credits |
| `sound_test` | 36 | Sound test |

The full list of all 38 screens is in `MENU-SYSTEM.md` (the function naming notes).

### Levels

For `level.load` (the runs, 2026-11-29). By name: `levels.TATOOINE_TRAINING` (0) ... `levels.VADERS_DEATH_STAR` (16), see `CONSTANTS.md`.

| Level | What it is |
|---|---|
| 0 | Tatooine training |
| 1 | Death Star Attack |
| 2 | Ison Corridor |
| 3 | Battle of Hoth |
| 4 | Prisons of the Maw |
| 5 | Razor Rendezvous |
| 6 | Vengeance on Kothlis |
| 7 | Imperial Academy Heist |
| 8 | Raid on Bespin |
| 9 | Battle of Endor |
| 10 | Strike at the Core |
| 11 | Death Star Escape |
| 12 | The asteroid chase |
| 13 | The sound test scene (a TIE flying past). A spawns a cloud car; no sound or music, and pausing crashes. |
| 14 | The Strike at the Core ending cutscene, then the medal screen (which crashes) |
| 15 | Endurance |
| 16 | Vader's Death Star |

### Sounds

See [sfx](#sfx), [music](#music) and [Constants](#constants): every named sound and song is in `CONSTANTS.md`.
The main menu's music is `music.ROGUE_LEADER_TITLE` (group 88, song 38), volume 116.
