@echo off
rem Runs tools\build.ps1 the same way as running it from the tools folder.
rem With no args it uses tools\game.rvz (the script default). Extra args pass through,
rem e.g.  build.bat -NoPause
cd /d "%~dp0tools"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0tools\build.ps1" %*
exit /b %ERRORLEVEL%
