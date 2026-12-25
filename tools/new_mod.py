#!/usr/bin/env python3
"""Starts a new Lua mod from the project's defaults (mods/mod_defaults.json).

    python tools/new_mod.py my_mod "My Mod"           -> build/windows/mods/my_mod and mods/my_mod
    tools\\new_mod.bat                                asks for the id and the name

Makes mod.json (name, id, version from the defaults, description, dependencies) and a mod.lua
that writes one line to debug\\lua.log. author, game_version and api_version are left to
mod_defaults.json (3DTwinkie, ...), so changing that file changes every mod; tools/pack_r2mod.py
writes them into the package. Never overwrites an existing folder.
"""
import json
import os
import re
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

MOD_LUA = """-- {name}: (what it does, in a line or two: the launcher's MODS page shows mod.json's description)
-- API: API\\LUA-API.md. Edit while the game runs and press Ctrl+R in the menus to reload.

log(("%s %s by %s loaded"):format(mod.title, mod.version, mod.author))
"""


def main():
    args = sys.argv[1:]
    if not args:
        mod_id = input("Mod id (folder name: letters, digits, _): ").strip()
        name = input("Mod name (shown in the launcher): ").strip()
    else:
        mod_id = args[0]
        name = args[1] if len(args) > 1 else ""
    mod_id = re.sub(r"[^a-z0-9_-]", "_", mod_id.lower()).strip("_-")
    if not mod_id:
        print("no id given")
        return 2
    name = name or mod_id.replace("_", " ").title()
    defaults = {}
    for p in (os.path.join(REPO, "mods", "mod_defaults.json"), os.path.join(REPO, "build", "windows", "mods", "mod_defaults.json")):
        if os.path.isfile(p):
            with open(p, encoding="utf-8-sig") as f:
                defaults = json.load(f)
            print("defaults: %s" % p)
            break
    manifest = {
        "name": name,
        "id": mod_id,
        "version": defaults.get("version", "0.1.0"),
        "description": "",
        "dependencies": [],
    }
    made = 0
    for tree in (os.path.join(REPO, "build", "windows", "mods"), os.path.join(REPO, "mods")):
        if not os.path.isdir(tree):
            continue
        d = os.path.join(tree, mod_id)
        if os.path.exists(d):
            print("%s is already there: left as it is" % d)
            continue
        os.makedirs(d)
        with open(os.path.join(d, "mod.json"), "w", encoding="utf-8", newline="\n") as f:
            f.write(json.dumps(manifest, indent=2) + "\n")
        with open(os.path.join(d, "mod.lua"), "w", encoding="utf-8", newline="\n") as f:
            f.write(MOD_LUA.format(name=name))
        print("made %s (mod.json + mod.lua)" % d)
        made += 1
    print("author %s, game_version %s, api_version %s come from mod_defaults.json" % (
        defaults.get("author", "?"), defaults.get("game_version", "?"), defaults.get("api_version", "?")))
    return 0 if made else 1


if __name__ == "__main__":
    sys.exit(main())
