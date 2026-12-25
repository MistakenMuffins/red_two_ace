@echo off
setlocal EnableDelayedExpansion
rem One click: apply every edited level script, then start Red Two on the modded disc.
rem game.iso is only read; edits go into game-modded.iso.
rem Run "play-modded.bat nolaunch" to apply without starting the game.
cd /d "%~dp0"

set "TOOLS=%~dp0debug\level-scripts\tools"
set "EDIT=%~dp0debug\level-scripts\edit"
set "DONE= "
set "COUNT=0"

for %%F in ("%EDIT%\l??-*.r2s") do (
    set "NAME=%%~nF"
    set "LVL=!NAME:~0,3!"
    echo !DONE! | findstr /c:" !LVL! " >nul
    if errorlevel 1 (
        set "DONE=!DONE!!LVL! "
        set /a COUNT+=1
        echo Applying !LVL! ...
        pushd "%TOOLS%"
        python r2scripts.py apply !LVL!
        set "RC=!errorlevel!"
        popd
        if not "!RC!"=="0" (
            echo.
            echo Applying !LVL! failed. The game was not started.
            pause
            exit /b 1
        )
    )
)

if "%COUNT%"=="0" echo No edited .r2s files found; launching the existing modded disc.

if not exist "%~dp0game-modded.iso" (
    echo game-modded.iso not found. Nothing to launch.
    pause
    exit /b 1
)

if /i "%~1"=="nolaunch" (
    echo Applied. Not launching ^(nolaunch^).
    exit /b 0
)

start "" "%~dp0build\windows\red_two.exe" --disc "%~dp0game-modded.iso"
