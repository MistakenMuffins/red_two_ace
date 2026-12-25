# Rogue Sprite Trees (tools\sprite_trees\rogue_sprite_trees.py)

Makes 2D sprite trees (billboards / crossed cards) for fast-flying forest areas. Each tree is grown as a
small 3D model of trunk, branch tiers and needle or leaf clumps. It is lit with a sun, ambient light and
crown shading, then rendered side-on into an RGBA sprite. Because the tree is 3D, the same tree can be
rendered from 2 or 4 angles, so crossed cards match each other.

All pixels are generated from scratch. No Rebel Strike, Rogue Leader or third-party pixels are used, so
the output can ship in mods.

## Needs
Python 3.9+ with numpy and Pillow (`pip install numpy pillow`). This is NOT a Blender add-on: don't install it in Blender.
Easiest: double-click `make_sprite_trees.bat` (installs numpy/Pillow if missing, writes everything to `debug\sprite_trees\`).

## Use
```
python tools\sprite_trees\rogue_sprite_trees.py --all --out debug\sprite_trees
python tools\sprite_trees\rogue_sprite_trees.py --preset redwood --count 8 --out debug\sprite_trees\redwood --preview debug\sprite_trees\forest.png
```
Options:
- `--preset` redwood (dense dark redwood with crown, 60-95 m), endor (Rebel Strike-style far tree: full-height
  trunk, flat drooping frond tiers, ~19% opaque like RS's 10-21%, 70-110 m), pine (24-34 m), fir (18-28 m), jungle (Yavin-style broadleaf, 40-60 m), dead, bush.
- `--count` number of different trees (seeds `--seed`, seed+1, ...).
- `--views` 1 = one camera-facing billboard, 2 = cross cards (0/90 deg, default), 4 = star (0/45/90/135 deg),
  8 or 16 = impostor views round the full circle (16 = every 22.5 deg, what Rebel Strike uses; the game would pick
  the view from the camera angle). No .glb is written for 8/16.
- `--styles` per-tree variety inside a set. Default `mix`: normal, long (long hanging needles/leaves), dense (covered
  in foliage, starting lower) in turn, with exactly one bare tree (no leaves) per set of 3 or more. Or a comma list,
  e.g. `--styles long,dense`. The style of each tree is written in the JSON.
- `--crown-cut 0.85` cuts the tree at that fraction of its height so the canopy layer is the roof (RS Endor sprites have no crown).
- `--bright 2` makes a light base colour for the game to tint (RS bakes foliage around RGB 150-180,160-190,110-130).
- `--cell WxH` sprite size in px. The default is the preset's height (redwood 512) with an automatic width.
- `--alpha soft|cutout` keeps coverage alpha (default; the game's alpha test does the cut) or snaps to 0/255.
- `--preview file.png` renders a test forest: camera just over the treetops, Yavin-style raised forest floor
  (the lower ~38% of each tree is under the ground, so bare trunks never show), haze and alpha test.
- Takes about 1.5 s per tree per view.

Rebel Strike-style set:
```
python tools\sprite_trees\rogue_sprite_trees.py --preset endor --count 4 --views 16 --alpha cutout --crown-cut 0.85 --out debug\sprite_trees\endor16
```

## Output per preset
- `<preset>_atlas.png` + `<preset>_atlas.json`: every variant and view in one power-of-two atlas. The JSON has
  UV rects, the card's size in metres, the tree's height, the pivot (bottom centre = trunk base) and the settings used.
  Each view also has `coverage` (opaque share) and `quads`: RS-style overdraw trim, the sprite cut into 8 columns with up
  to 8 row-run quads each (0..1 card units, y down), so the engine can draw only the parts with pixels (~45% of the card).
- `<preset>_NN.png`: one tree's views side by side.
- `sprite_<preset>_NN.glb`: the crossed-card model of that tree (alpha MASK, double-sided, 4 triangles for 2 views,
  white COLOR_0 so Red Two draws the baked light as it is). `--models <folder>` also copies them there.
  Red Two: put them in `build\windows\leveleditor\models\` (the .bat does). The level editor's TERRAIN > TREES
  lists them as SPRITES: <GROUP>, and SPRITE FOREST paints a raised forest with them round its foot.

## Notes
- Colour is bled into the transparent pixels so mipmaps don't get dark fringes.
- Lighting is baked from the upper left of each view (a sun at about 40 deg).
- Redwoods have a 25% chance of a broken top, where a short bare trunk stub pokes above the foliage.
