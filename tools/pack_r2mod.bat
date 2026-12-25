@echo off
rem Packs Lua mods into .r2mod packages (build\r2mod\<id>-<version>.r2mod), with mod_defaults.json filled in.
rem Drag one or more mod folders onto this file, or a .r2mod to check it. No arguments: packs every
rem mod in build\windows\mods. Log: debug\r2mod-pack.log
cd /d "%~dp0.."
if "%~1"=="" (
    python tools\pack_r2mod.py --all
) else (
    python tools\pack_r2mod.py %*
)
pause
