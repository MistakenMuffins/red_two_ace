#!/usr/bin/env python3
"""Merges the sound catalog's sound effects into debug\\sounds.txt, so every id of the game's sound table has a line.

    python tools\\merge_sound_catalog.py
    python tools\\gen_constants.py          (then build: the SOUND BROWSER's list is game_constants.h kSoundNames)

Run both again after a catalog update (debug\\sound_catalog\\sounds.json, made by its tools\\build_catalog.py) or after
naming sounds in game with the Sound Namer mod (mods\\sound_namer\\names.json).

The Sound Namer's names win over everything: an id it named gets that name and category (with a ? when it was saved
UNSURE, none otherwise), in its hand-written line when it has one (the line's note kept), else in the block.

The hand-written sfx lines in sounds.txt win: an id that has one keeps its name and category. Every other id (1 up to
the last; 0 is the empty entry) goes into one block at the end of the file, between the two "Sound catalog" marker
lines, made again on each run (nothing else in the file changes):
    sfx   0x001  engine          X-wing engine (out)        # cockpit copy 0x002
- a name from the code that plays it as the catalog has it, a guess with its trailing ?;
- a sound never played: "unknown 0x1F3" in the unknown category (the catalog's hint as a note);
- outside / cockpit copies (the cockpit copy is the next id, FINDINGS.md "Outside and cockpit copies") noted both ways.
gen_constants.py takes the block's lines into kSoundNames (the browser's list) but not into the sound.* constants:
a constant's name must not change when the catalog renames a sound.
"""
import argparse
import json
import os
import re

BEGIN = "# ---- Sound catalog: made by tools\\merge_sound_catalog.py from debug\\sound_catalog\\sounds.json (run it again " \
        "after a catalog update; the hand-written lines above win) ----"
END = "# ---- end of the sound catalog ----"
SFX = re.compile(r"\s*sfx\s+(0x[0-9A-Fa-f]+|\d+)\s+\S+")


def base(name):
    """The name without its view: ("X-wing engine", "out") for "X-wing engine (out)", a guess's ? kept apart."""
    m = re.match(r"(.*)\((out|cockpit)\)(\??)$", name.strip())
    return (m.group(1).strip() + m.group(3), m.group(2)) if m else (None, None)


def main():
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--catalog", default=os.path.join(root, "debug", "sound_catalog", "sounds.json"))
    ap.add_argument("--sounds", default=os.path.join(root, "debug", "sounds.txt"))
    ap.add_argument("--names", default=os.path.join(root, "mods", "sound_namer", "names.json"))
    a = ap.parse_args()

    named = {}  # the Sound Namer's: id -> (category, name)
    if os.path.exists(a.names):
        with open(a.names, encoding="utf-8") as f:
            for page in json.load(f).values():
                for key, n in (page.items() if isinstance(page, dict) else []):
                    if isinstance(n, dict) and str(n.get("name", "")).strip():
                        name = str(n["name"]).replace("#", "no.").strip().rstrip("?").strip()
                        named[int(key, 0)] = (str(n.get("category") or "unknown").split()[0], name + ("?" if n.get("unsure") else ""))

    with open(a.catalog, encoding="utf-8") as f:
        rows = {r["id"]: r for r in json.load(f)["sfx"]}
    with open(a.sounds, "rb") as f:
        raw = f.read()
    nl = "\r\n" if b"\r\n" in raw else "\n"
    lines = raw.decode("utf-8").replace("\r\n", "\n").split("\n")
    # the file without the old block, and the ids it names by hand
    kept, inside = [], False
    for l in lines:
        if l == BEGIN:
            inside = True
        elif l == END:
            inside = False
        elif not inside:
            kept.append(l)
    while kept and kept[-1] == "":
        kept.pop()
    hand = {int(m.group(1), 0) for m in (SFX.match(l.partition("#")[0]) for l in kept) if m}
    renamed = 0
    for k, l in enumerate(kept):  # (a hand-written line the namer renamed: its name and category, its note kept)
        m = SFX.match(l.partition("#")[0])
        if m and int(m.group(1), 0) in named:
            i = int(m.group(1), 0)
            cat, name = named[i]
            note = l.partition("#")[2].strip()
            line = f"sfx   0x{i:03X}  {cat:<15} {name}"
            kept[k] = f"{line:<70} # {note}" if note else line
            renamed += 1

    out, counts = [], {}
    for i in sorted(rows):
        r = rows[i]
        if i == 0 or i in hand:
            continue
        name = r["name"].replace("#", "no.").strip()
        cat = r["category"] or "unknown"
        notes = []
        if i in named:
            cat, name = named[i]
            notes.append("named in game (Sound Namer)")
        elif r["status"] == "unknown":
            hint = name.strip("? ")
            name, cat = f"unknown 0x{i:03X}", "unknown"
            if hint:
                notes.append(f"never played; catalog: {hint}")
        else:
            b, view = base(name)
            twin = rows.get(i + 1 if view == "out" else i - 1) if view else None
            if twin and base(twin["name"])[0] == b and base(twin["name"])[1] != view:
                notes.append(f"{'cockpit' if view == 'out' else 'outside'} copy 0x{twin['id']:03X}")
        counts[cat] = counts.get(cat, 0) + 1
        line = f"sfx   0x{i:03X}  {cat:<15} {name}"
        out.append(f"{line:<70} # {'; '.join(notes)}" if notes else line)
    text = kept + ["", BEGIN] + out + [END, ""]
    with open(a.sounds, "wb") as f:
        f.write(nl.join(text).encode("utf-8"))
    print(f"{len(hand)} hand-written ids kept ({renamed} renamed in game), {len(out)} from the catalog "
          f"({sum(1 for i in named if i not in hand)} of them named in game): " +
          ", ".join(f"{n} {c}" for c, n in sorted(counts.items(), key=lambda x: -x[1])))
    print(f"wrote {a.sounds}")


if __name__ == "__main__":
    main()
