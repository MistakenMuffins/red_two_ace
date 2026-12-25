@echo off
rem Starts a new Lua mod (build\windows\mods\<id> and mods\<id>) from mods\mod_defaults.json.
cd /d "%~dp0.."
python tools\new_mod.py %*
pause
