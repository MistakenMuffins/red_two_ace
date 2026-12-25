# Red Two modding findings: summary (2026-11-28)

What we've learned so far from the debug overlay runs on Red Two (GameCube Rogue Leader recomp, GSWE64, red_two v1.4 / 3e6b9cd). Each section covers what we know, what it makes possible for mods, and what's still unknown.

Sources: [debug-overlay/FINDINGS.md](debug-overlay/FINDINGS.md), [debug-overlay/names.txt](debug-overlay/names.txt), the play-testing notes and logs from Ison Corridor (l02), Hoth (l03), Kothlis (l06) and the Death Star.

**Status key:** ✅ confirmed in game · 🟡 seen in logs, likely · ❓ unknown

---

## At a glance

| Area | Status | Key address / offset | Opens up |
|---|---|---|---|
| Ship / object type IDs | ✅ | level record word 0 >> 16 = class id | Naming, filtering, ship swap, spawn editor |
| Player position & speed | ✅ | craft +0xA8 | Teleport, speed mods, trackers |
| Ship states 0–8 | ✅ | craft +0x370 | State hooks (on death, on dock, on respawn) |
| Health | ✅ | craft f32 +0x6F4, others s32 +0xE4 | Health mods, boss HP, health bars |
| Damage & friendly fire | ✅ | ObjectDamage 0x7FCDCD14, CraftHitIgnored 0x7FC3B958 | Damage hooks, friendly fire, damage scaling |
| Spawning | 🟡 | caller 0x7FCDC9B0, destroy 0x7FCDCF58 | Spawn hooks, endless waves, custom spawns |
| Mission scripts | ✅ format / 🟡 ops | ScriptRun, per-frame list run from 0x7FC96B4C | Mission editor, event hooks, custom objectives |
| Object death/hit scripts | ✅ | record + [info+0x18] / +0x20 | Per-object events, new win/fail targets |
| Parts and sequences | ✅ | part setup run from 0x7FC025A4 | Sequence skip/hold, chapter select |
| Terrain | ❓ | heightmap state +0x30/+0x34 | Level viewer (later) |

---

## 1. Entity type IDs (code names → ship names)

**What we know**
- The craft **pointer** changes every mission (it's just where that craft lives in memory), so it can't identify a ship.
- The craft **vtable** does identify a code type: X-wing (player) 0x7FDC75B8, Snowspeeder 0x7FDC5838, Y-wing 0x7FDC80F8, AT-PT 0x7FDD2294, TIE fighter 0x7FDCE9C8.
- The **class id** is better. Each spawned object has a level record (StatsObjectAdded's r5). Its word 0's high half is the class id, and word 2 is the record size (0xE8, 0xF4, ...). Different ships can share one vtable (0x7FDD2804 is used by both the X-wing 0x77 and 0x6E), but each kind has its own class id.
- 45+ classes are named in `names.txt`. A few: 0x23 TIE fighter, 0x25 TIE interceptor, 0x77 X-wing, 0x7A Y-wing, 0x6C A-wing, 0x6D B-wing, 0x71 Millennium Falcon, 0x9B AT-AT, 0x9C AT-ST, 0x9D AT-PT, 0x65 medical frigate, 0x67 rebel transport, 0x68 Mon Cal cruiser, 0x69 Home One, 0x2B Star Destroyer bridge.
- **Class 0x87 is an invisible flight-group object.** One spawns with every wave (1 per TIE batch at Ison, 2–3 per AT-PT group on Kothlis, one in front of the A-wing trio). Waves look like "group object + its ships".
- Several classes have a second "Endor?" variant (X-wing 0x6E, Y-wing 0x6F, A-wing 0x78, frigate 0x64).

**What it opens up**
- A type lookup for the mod API: `r2_object_class(obj)` and names for logs and UI.
- **Ship swap:** knowing the player vtables and class ids is step one for swapping the player's craft.
- Spawn editor and mission viewer can show real names instead of numbers.

**Still unknown**
- How the class id maps to a model, stats and AI (the class table itself hasn't been found).
- What the "Endor" variants change (model, loadout, or just placement).
- Whether the player's craft is chosen by class id, by vtable, or by a separate selection value. This is the key question for mid-mission ship swap.

---

## 2. Player craft: position, speed, states

**What we know**
- ✅ Position at craft +0xA8 (right after the 3x3 rotation matrix at +0x84). Cruise is about 183 units/s, braking about 79, and a snowspeeder boost goes 176 → 262.
- The player craft pointer is at 0x7FDEFE14.
- ✅ **Ship state at craft +0x370** (mapped by play-testing):

| State | Meaning |
|---|---|
| 0 | Flying normally |
| 1 | Destroyed |
| 2 | Dead, a frame before respawn |
| 3 | Docking cutscene |
| 4 | Undocking cutscene |
| 5 | Between docking and undocking |
| 6 | Out of bounds, being turned back |
| 7 | Other cutscene |
| 8 | Respawn fly-in |

  The logs show the expected sequences: 1 → 2 → 8 → 0 on a death and 3 → 5 → 4 → 0 on docking.
- AreaTriggerUpdate is never called for the player's craft.
- Camera: game matrices at view +0x74 (3x4) and +0xA4 (4x4). The radar globe has its own camera (fov 100), which the overlay skips.

**What it opens up**
- Hook API events: `on_player_death`, `on_dock`, `on_undock`, `on_respawn`, `on_out_of_bounds`, keyed off +0x370 changes.
- **Ship swap:** docking (states 3 → 5 → 4) is the game's own swap. Hooking state 5 is the most natural place to try a mid-mission swap.
- Teleport, speed changes, position trackers and world-to-screen labels (already working in the overlay).

**Still unknown**
- Where velocity, throttle and boost are stored (speed is currently worked out from position change).
- What the game does in state 5 to replace the craft, and whether it can be triggered outside a dock.

---

## 3. Health

**What we know**
- ✅ Crafts: float at **+0x6F4**. X-wing starts at 180, Y-wing at 420. CraftDestroy fired at -70 and -10, so health can go below zero.
- ✅ Every other object: signed 32-bit integer at **+0xE4**. Full values: TIE fighter 20, probe droid 25, TIE interceptor 40, AT-PT 55, AT-ST 250, Death Star tower 400, Star Destroyer bridge 10000.
- ✅ **"Second life" flag at object +0x108.** At 0 health with +0x108 == 1, the object is restored to `[info+0x10]` health (1000 if there's no info), +0x108 becomes 2, and a replacement can spawn. The medical frigate does this: the first "death" swaps in a replacement (class 0x65, 10 hp) and plays a cutscene.
- Health bars for allies and enemies work in the overlay.

**What it opens up**
- Health mods: god mode per object, tougher bosses, one-hit kills, health multipliers per class.
- "Protect the target" missions with custom health.
- The second-life flag gives a ready-made "phase 2" mechanic for bosses.

**Still unknown**
- Where max health comes from for non-crafts (probably the class table or `info+0x10`).
- Shields, if the game has a separate value for them.

---

## 4. Damage and friendly fire

**What we know**
- ✅ **ObjectDamage at 0x7FCDCD14**: object in r3, hit record in r4.
- Hit record: +0x04 attacker handle (the player is `[0x7FDEFE14]+0x14`), +0x0C type (2 = ion, 7 = kill), +0x10 amount.
- ✅ **Same-team check:** if the attacker's team (+0x08: 1 rebel, 2 imperial) matches the target's, ObjectDamage returns -1 and does nothing.
- Crafts have a second check, **CraftHitIgnored at 0x7FC3B958** (a craft virtual method).
- ✅ The overlay's **Friendly fire** setting sets the player's team to 0 during the call, which passes both checks. **Confirmed: allies explode.**
- Every player hit now logs a `HIT by player` line with target, team, type, amount and health before/after.

**What it opens up**
- A `on_damage(target, attacker, type, amount)` hook that can change or cancel damage. This is the single most useful hook for the API.
- Friendly fire, damage multipliers, ion-only weapons, invincible allies or enemies.
- Team changes, such as defecting craft or a free-for-all mode.
- Killing any object "the game's way" (a type 7 hit with no attacker), which the overlay's [DEATH] event already uses.

**Still unknown**
- The full list of hit types beyond 2 and 7.
- Where weapon damage amounts come from (per weapon or per class).
- Whether kills of allies count against the mission score.

---

## 5. Spawning

**What we know**
- 🟡 Every StatsObjectAdded call (1,322 in one run) came from **0x7FCDC9B0**, with r3 = stats, r4 = new object, r5 = its level record. This function is the best lead for the spawner.
- StatsObjectDestroyed always comes from **0x7FCDCF58**, with r4 = the object.
- Level record: word 0 high half = class id, word 1 high half = the object's script id (the frigate is 0x46), word 2 = record size, words 4–6 look like x, y, z.
- Waves are switched on by script actions that name object groups (see section 6), and each wave has a 0x87 flight-group object.
- The overlay writes a `spawns.csv` per run: time, class, name, script id, position, team, health, and the trigger that fired just before.

**What it opens up**
- `on_spawn` / `on_destroy` hooks.
- Endless waves, custom spawn counts, replacing one class with another at spawn time (for example TIEs → interceptors).
- A spawn map per event, as the base for a mission/level viewer.

**Still unknown**
- The spawner's real entry point and arguments (0x7FCDC9B0 is a caller, not yet decoded).
- Whether we can spawn an object from scratch, or only re-activate records the level already contains.
- The full level record layout (rotation, AI, flight-group link).
- The game's full object list (the overlay only tracks crafts through WeaponInit plus spawn events).

---

## 6. Mission scripts

Mission scripting lives in L3D files (built with CPunsh). At runtime, a script is a list of triggers in memory.

**What we know**
- ✅ **Trigger layout:** `{u8 enabled, u8 conditions, u8 actions, 0} {u16 size in words, 0}`, then records `{u8 op, u8 words including itself, args...}`, conditions first.
- ✅ A trigger fires when byte 0 goes 01 → 00. A trigger with no conditions fires on its first run.
- The per-frame mission list is run from 0x7FC96B4C (ScriptRun is hooked by the overlay).
- **Ops decoded so far:**

| Op | Kind | Meaning | Status |
|---|---|---|---|
| C11 (flag, value) | condition | mission flag equals value | ✅ |
| C14 (0x80 \| flag, value) | condition | also reads mission flags; differs from C11 somehow | 🟡 |
| C12, C02 | condition | unknown; may be "wait until voice lines finish" | ❓ |
| A1E (n) | action | play cutscene n (1E(0000) is the mission-start cutscene) | ✅ |
| A2F (rr nn) | action | end mission/part: **rr 00 = success, 01 = failure** (reversed from the old note in hle_game.cpp) | ✅ |
| A54 (vv xx) | action | set mission flag xx to vv | ✅ |
| A51 | action | set counter (setting one can cascade several stages) | 🟡 |
| A1A, A4A | action | voice lines | 🟡 |
| A1D (n) | action | show message n | 🟡 |
| A4D | action | start a timer | 🟡 |
| A23, A24 | action | activate/deactivate object group (groups 0x09, 0x0C, 0x16, ...) | 🟡 |
| A1B, A2D | action | refer to an object by script id (e.g. 0x46 frigate) | ❓ |

- ✅ **Flags are one shared set.** C11 and C14 read the same flags A54 sets. A trigger that sets its own flag (e.g. `WHEN C14(CB00) ... A54(014B)`) only runs once.
- Counters exist: each Ison transport death adds 1 to counter 1, and at 6 the mission fails.
- The overlay writes a readable `scripts.txt` per run (WHEN/THEN for each list), and op names can be set in `names.txt` (`cond NN = ...`, `action NN = ...`).
- **Control from the overlay works:** fire any waiting trigger (d-pad), hold a trigger so it never fires (F11), pause all scripts (F12), and force the mission's own win (F4).

**Ison Corridor (l02) as decoded with the notes:** 3 sequences. #25 and #26 start sequence 2 (with or without the A-wing docking cutscene), #7 goes to the final cutscene, #2 and #5 are wins hidden until the final sequence, #6 and #57 are fails ("The transports have been destroyed").

**What it opens up**
- **Mission editor:** since triggers are plain bytes, a mod can add, remove or rewrite conditions and actions, or patch the L3D data before load.
- Hook API: `on_trigger_fired`, `hold_trigger`, `fire_trigger`, `set_flag`, `get_flag`, `pause_scripts`. All of these already exist in the overlay as debug controls.
- Custom objectives, alternate endings, new waves on any event, sequence skip for testing.

**Still unknown**
- C12, C02, and how C14 differs from C11.
- Exact meaning of A23/A24, A1B/A2D and the other unnamed ops.
- Where timers and counters live, and how to read them.
- How the runtime lists map back to the L3D/CPunsh file format, which a real editor needs to write new missions to disk.

---

## 7. Per-object death and hit scripts

**What we know**
- ✅ Some objects carry their own trigger lists, separate from the mission script. When an object's health reaches 0, ObjectDamage (at 0x7FCDCF20) runs the list at `record + [info + 0x18]`. A hit (at 0x7FCDCE58) runs the `+0x20` list. Here `record` = obj+0xEC (its level record) and `info` = f_7FC21410(record).
- ✅ The medical frigate's death list is one trigger with no conditions: `A1D(0009) A2F(0100)`, meaning message 9, then mission failed.
- ✅ The frigate has **two** death scripts: #46 in part 1 (message 9, fail) and #31 in part 2 (message 8, fail).
- Transports use death scripts to count losses and play voice lines, with different flags and voice lines in part 2.
- The overlay shows these as [DEATH] entries and can fire them by killing the object the game's way.

**What it opens up**
- Make any object a win or fail target, or attach new events to a kill ("destroy this turret to open the gate").
- On-hit events: alarms, reinforcements, or a boss changing phase when hit.

**Still unknown**
- Which classes or records have hit scripts in practice.
- The full layout of the `info` block (+0x10 second-life health, +0x18 death list, +0x20 hit list are known).

---

## 8. Mission parts and sequences

**What we know**
- ✅ A mission loads in **parts**. Each part starts with a setup list run from **0x7FC025A4**, and the scene and objects are reloaded (new addresses). A success (A2F rr 00) goes to the next part, or wins in the last part.
- A part is a reload. It's often a new area (the Death Star trench), but not always (Ison's part 2 is the same space, reloaded).
- Within a part, the stages you see are driven by **flags and cutscenes**.
- Examples:
  - Ison Corridor: 2 parts (8136069C = sequences 1 and 2, 813CBB04 = sequence 3). Sequence 2 starts inside part 1 with cutscene 1 or 2.
  - Death Star: part 1 8116DD44 (towers), part 2 810ED7CC.
  - Hoth: one part for the whole mission. The AT-AT stage starts with cutscene 1 at about 102 s.
- A sequence or cutscene can't be repeated once it has played.
- The overlay shows part, last cutscene and last flag set, and sequences can be named in `names.txt` (`seq lNN part P [cutscene C] = name`, or `seq lNN flag FF = name`).

**What it opens up**
- Chapter select and "start at sequence N" for testing or speedrun practice.
- Holding a sequence open (hold the trigger that ends it), which a mod needs to add its own content before the mission moves on.
- A mission flow chart per level for the editor.

**Still unknown**
- How many parts and stages every level has (being mapped by play).
- Whether a part can be loaded directly (for example, start the Death Star at the trench).
- Where the current part index is stored.

---

## 9. Voice lines

**What we know**
- 🟡 VoiceEnqueue is hooked, and voice lines log with the IDs `tools/r2voice.py` uses (356, 1321, 1599, 2343, ...).
- In testing, the next sequence can wait until voice lines finish.

**What it opens up**
- Custom or replaced radio lines, subtitles, and "play line N" from a mod.

**Still unknown**
- Which condition waits for the voice queue (C12 or C02 are the candidates).

---

## 10. Terrain

**What we know**
- ❓ The terrain patch lookup didn't work (the guessed matrix layout was wrong).
- Kothlis and Hoth use a heightmap. Its state's +0x30/+0x34 hold floats (4000, 8500), not the u16 width/rows from the notes.

**What it opens up (later)**
- A level viewer and, eventually, terrain editing.

**Still unknown**
- Most of it: the heightmap layout, scale, and how patch-based levels work.

---

## Known addresses

| Address | What |
|---|---|
| 0x7FDEFE14 | Player craft pointer |
| 0x7FC3E528 | CraftDestroy |
| 0x7FCDCD14 | ObjectDamage (r3 obj, r4 hit) |
| 0x7FCDCE58 | ObjectDamage: runs the hit script |
| 0x7FCDCF20 | ObjectDamage: runs the death script |
| 0x7FCDCF58 | Calls StatsObjectDestroyed |
| 0x7FC3B958 | CraftHitIgnored (craft virtual) |
| 0x7FCDC9B0 | Calls StatsObjectAdded (spawner lead) |
| 0x7FC21410 | Returns a record's info block |
| 0x7FC96B4C | Runs the per-frame mission script |
| 0x7FC025A4 | Runs a part's setup script |

## Known offsets

| Offset | On | What |
|---|---|---|
| +0x08 | object | team (1 rebel, 2 imperial) |
| +0x84 | craft | 3x3 rotation |
| +0xA8 | craft | position |
| +0xE4 | non-craft | health (s32) |
| +0xEC | object | level record pointer |
| +0x108 | object | second-life flag (1 armed, 2 used) |
| +0x370 | craft | state 0–8 |
| +0x6F4 | craft | health (f32) |

---

## Suggested next steps for the modding API

1. **Turn the overlay's hooks into API hooks.** Damage, spawn/destroy, script trigger and ship state are already observed. Exposing them in `r2mod.h` gives a useful first API.
2. **Decode the spawner at 0x7FCDC9B0** so a mod can spawn objects, not just watch them.
3. **Find the player craft selection** (and what docking state 5 does) for mid-mission ship swap.
4. **Name the remaining script ops** (C12, C02, A23/A24, timers, counters) by playing levels with `scripts.txt` on.
5. **Map scripts back to L3D files** so a mission editor can save changes to disk, not just patch memory.
