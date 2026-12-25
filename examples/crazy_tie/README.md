# Crazy TIE

The sample mod for Red Two's Lua mod API. In every mission one TIE fighter flies at twice the speed and attacks
you, pass after pass. Shoot it down and another comes a few seconds later.

- Install: copy this folder into `mods\` next to `red_two.exe` (or pack it: `python tools\pack_r2mod.py examples\crazy_tie`
  and drop the `.r2mod` in `mods\`), then switch it on in the MODS page.
- Settings (MODS page, Mod settings): the TIE's speed (1 to 5 times) and the seconds before the next one.
- Read `mod.lua` with `API\MODDING-GUIDE.md`: every line says what it does.
