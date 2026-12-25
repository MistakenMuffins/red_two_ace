@echo off
rem Rogue Sprite Trees: double-click to make every tree type + forest previews.
rem Output: debug\sprite_trees\ (next to tools\). Needs Python 3 (numpy + Pillow get installed if missing).
cd /d "%~dp0"
python -c "import numpy, PIL" 2>nul || python -m pip install --user numpy pillow
python rogue_sprite_trees.py --all --count 8 --out "%~dp0..\..\debug\sprite_trees" --models "%~dp0..\..\build\windows\leveleditor\models"
python rogue_sprite_trees.py --preset endor --count 4 --views 16 --alpha cutout --crown-cut 0.85 --out "%~dp0..\..\debug\sprite_trees\endor16"
echo.
echo Done. Open debug\sprite_trees\ for the sprites, atlases and preview_*.png.
echo The sprite_*.glb trees went to build\windows\leveleditor\models (TERRAIN ^> TREES in the level editor).
pause
