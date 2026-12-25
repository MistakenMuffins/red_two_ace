# Updating red_two (merging a new upstream version into our mods)

Our modding work lives on the `mods` branch, which starts from upstream tag `v1.4`.
Remotes in C:\RedTwo\ModdedAPI:

- `origin`   = the project's fork on GitHub (where `mods` is pushed)
- `upstream` = https://github.com/gminustwo/red_two (the original project)

Never copy a new red_two release over the folder. Always merge it with git.

## One-time setup (already done once, kept here for reference)

The folder started as a plain clone of red_two at `v1.4` with all mod work as
uncommitted changes. It was turned into a branch like this:

```
git remote rename origin upstream
git remote add origin https://github.com/<your-github-user>/red_two.git
git checkout -b mods            # starts at v1.4, keeps all local changes
git add -A                      # .gitignore keeps game data and builds out
git commit -m "Mod work on top of red_two v1.4"
git push -u origin mods
```

Never committed (in `.gitignore`), because game data must not go on GitHub and
GitHub rejects files over 100 MB: disc images (`*.rvz`, `*.iso`), `build/`,
`re_extract/`, `debug/models*`, and the recording logs in `debug/`.

## Before you start

1. Make sure nothing is half-finished: `git status` should be clean.
   Commit anything pending on `mods` first (`git add -A` then `git commit -m "..."`).
2. Push it so there is a backup: `git push origin mods`.
3. Optional safety net: `git tag mods-before-v1.5` (use the new version's name).

## 1. Fetch the new upstream version

```
git fetch upstream --tags
git tag --list "v*"          # the new tag should show up, e.g. v1.5
git log --oneline mods..v1.5 # what upstream changed since our base
```

## 2. Merge it into the mod branch

```
git checkout mods
git merge v1.5
git submodule update --init --recursive   # upstream may bump aurora / rcheevos
```

## 3. Resolve conflicts

- `git status` lists conflicted files ("both modified").
- Files we changed most and that will likely conflict: `CMakeLists.txt`,
  `src/runtime/hle_game.cpp`, `src/runtime/gfx/menu.cpp`, `src/runtime/input.cpp`,
  `src/runtime/hotkeys.cpp`, `src/runtime/settings.cpp/.h`, `tools/build.ps1`,
  `config/GSWE64/hooks.txt`, `config/GSWE64/symbols.txt`.
- Keep both sides: upstream's fix AND our hook/feature. Never pick "ours" or
  "theirs" for a whole file without reading it.
- After each file: `git add <file>`. When all are done: `git commit`.
- If it goes badly: `git merge --abort` puts everything back as it was.

## 4. Check hooks.txt and symbols.txt

- `config\GSWE64\hooks.txt`: every hook we added still has its line, and no
  address is hooked twice (upstream may now hook the same function itself).
- `config\GSWE64\symbols.txt`: upstream's new names merged with ours. If both
  name the same address, keep one name and note the other in `debug\functionNames.txt`.
- New upstream HLE replacements in `hle_game.cpp`: make sure none of them replaces
  a function we hook.

## 5. Full rebuild

Delete the build tree so nothing stale is reused, then rebuild (this also
re-creates `build\windows\gen\funcs.h`, which the generators read).

**Careful:** `build\windows\mods` and `build\windows\menus` are the copies the game
runs and you edit, and `build\` is not in git. First copy any new or changed files
from there back into the tracked `mods\` and `menus\` folders and commit them,
or move the whole `build\windows` folder aside instead of deleting it.

```
rmdir /s /q build\windows
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -Disc tools\game.rvz
```

Read `debug\build-log.txt` if it fails.

## 6. Regenerate the generated headers, then build again

```
python tools\gen_game_funcs.py    # src\runtime\game_funcs.h (gfn:: names)
python tools\gen_constants.py     # game_constants.h + API\CONSTANTS.md
powershell -ExecutionPolicy Bypass -File tools\build.ps1
```

Also check `src\runtime\game_addrs.h` (gaddr::k names): every address in it
must still exist. If a generator complains about a missing or duplicate name,
fix it in `debug\functionNames.txt` (merge, never overwrite).

## 7. Test

- Game boots, title screen, main menu (Lua menu and Ctrl+O original).
- Debug overlay, spawn menu, editor camera (Ctrl+E), pause menu.
- Mods load from `build\windows\mods` (check `debug\lua.log` for errors).
- Play one mission start to finish (win screen 28 -> 30).
- Ship swap (Tab), slow motion, cheats, savestate F5.

## 8. Finish

```
git push origin mods
```

