#!/usr/bin/env python3
"""Packs Lua mod folders into .r2mod packages, and checks packages.

    python tools/pack_r2mod.py build/windows/mods/cheats      one mod -> build/r2mod/cheats-1.0.0.r2mod
    python tools/pack_r2mod.py --all                          every mod in build/windows/mods
    python tools/pack_r2mod.py --check some.r2mod             check a package (what the game checks)
    python tools/pack_r2mod.py --mission mods/my_missions/levels/jade_moon
                                                              one custom mission -> a missions pack of its own
    tools\\pack_r2mod.bat                                     drag mod folders (or a .r2mod) onto it

A .r2mod is a zip: mod.json + mod.lua (or <id>.lua) at its top, thumbnail.png and the folders
scripts/ levels/ assets/ text/ as wanted. Only .lua .json .png .glb .txt .md .s8 .r2t .movie .wav files (and README /
LICENSE / CHANGELOG / CREDITS) may be in it: the game refuses any other file (src/runtime/mod_package.h).

mod_defaults.json (the mod's mods folder first, then the repository's mods/) fills every field the
mod's own mod.json leaves out (author 3DTwinkie, version, game_version, api_version, ...): the
packed mod.json has them all, so a package carries its own complete metadata. The mod's folder
itself is not changed.

Every step is printed and appended to debug/r2mod-pack.log.
"""
import argparse
import datetime
import json
import os
import re
import shutil
import sys
import tempfile
import zipfile
import zlib

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LOG = os.path.join(REPO, "debug", "r2mod-pack.log")

ALLOWED_EXT = {".lua", ".json", ".png", ".glb", ".txt", ".md", ".s8", ".r2t", ".movie", ".wav"}  # (as mod_package.cpp)
ALLOWED_BARE = {"readme", "license", "licence", "changelog", "credits"}
NOT_DEFAULTED = {"name", "title", "id", "description", "dependencies"}
KEY_ORDER = ["name", "id", "version", "author", "description", "game_version", "api_version", "dependencies"]
MAX_FILE = 64 << 20
MAX_TOTAL = 512 << 20
MAX_LUA = 1 << 20
MAX_FILES = 4096
MAX_DEPTH = 12


def log(msg=""):
    print(msg)
    try:
        os.makedirs(os.path.dirname(LOG), exist_ok=True)
        with open(LOG, "a", encoding="utf-8") as f:
            f.write(datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S") + "  " + msg + "\n")
    except OSError:
        pass


def bad_path(name):
    """why a path inside a package is refused (the game's own rules), or None"""
    if not name:
        return "an empty name"
    if len(name) > 200:
        return "a name longer than 200 characters"
    if name.startswith("/"):
        return "a path starting with /"
    if ":" in name:
        return "a drive or stream in the path (:)"
    if any(ord(c) < 0x20 or ord(c) == 0x7F for c in name):
        return "a control character in the path"
    parts = name.split("/")
    if len(parts) > MAX_DEPTH:
        return "folders more than %d deep" % MAX_DEPTH
    for p in parts:
        if not p:
            return "an empty folder name (//)"
        if p in (".", ".."):
            return "a path leaving the mod's folder (..)"
        if p.startswith("."):
            return "a hidden file or folder (name starting with .)"
        if p.endswith(" ") or p.endswith("."):
            return "a name ending in a space or dot"
    return None


def bad_kind(name):
    base = name.rsplit("/", 1)[-1].lower()
    if "." not in base:
        return None if base in ALLOWED_BARE else "a file without an extension (only README, LICENSE, CHANGELOG, CREDITS)"
    ext = base[base.rfind("."):]
    if ext in ALLOWED_EXT:
        return None
    return "a %s file (allowed: .lua .json .png .glb .txt .md .s8 .r2t .movie .wav; mods are Lua only)" % ext


def other_game(path):
    """why a .glb made from a game's files on the player's PC (rs_import.cpp / rs1_import.cpp / rl_import.cpp: <user folder>\\imported\\)
    is refused: nothing from Rebel Strike, Rogue Squadron 3D or the Rogue Leader disc is ever shipped; a mod names it
    ("rs:<name>", "rl:<model>@<detail>") instead"""
    if not path.lower().endswith(".glb"):
        return None
    try:
        with open(path, "rb") as f:
            head = f.read(20)
            size = int.from_bytes(head[12:16], "little") if len(head) == 20 and head[:4] == b"glTF" else 0
            js = f.read(min(size, 64 << 20))  # (the glTF JSON chunk: its asset.generator)
    except OSError:
        return None
    if b"rs_import" in js or b"rs1_import" in js or b"rl_import" in js:
        return "made from a game's files on this PC (imported\\): name it in the mod (\"rs:<name>\", \"rl:<model>@<detail>\") instead of shipping it"
    return None


def clean_id(s):
    out = ""
    for c in s.lower():
        if c.isalnum() and c.isascii() or c in "_-":
            out += c
        elif c in " .":
            out += "_"
    return out.lstrip("_-")[:64]


def load_json(path):
    with open(path, "r", encoding="utf-8-sig") as f:
        return json.load(f)


def find_defaults(mod_dir):
    for d in (os.path.dirname(os.path.abspath(mod_dir)), os.path.join(REPO, "build", "windows", "mods"), os.path.join(REPO, "mods")):
        p = os.path.join(d, "mod_defaults.json")
        if os.path.isfile(p):
            return p
    return None


def header_comment(path):
    out = []
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as f:
            for line in f:
                line = line.strip()
                if not line:
                    if out:
                        break
                    continue
                if not line.startswith("--") or line.startswith("--[["):
                    break
                line = line[2:].lstrip("-").strip()
                if not line or ("renam" in line and "folder" in line):
                    continue
                out.append(line)
                if len(out) >= 8:
                    break
    except OSError:
        pass
    return " ".join(out)


def pack(mod_dir, out_dir, skip_bad):
    mod_dir = os.path.abspath(mod_dir)
    folder = os.path.basename(mod_dir.rstrip("\\/"))
    log("--- packing %s ---" % mod_dir)
    if not os.path.isdir(mod_dir):
        log("  ERROR: not a folder")
        return None

    # mod.json, with the defaults filled in
    manifest = {}
    mj = os.path.join(mod_dir, "mod.json")
    if os.path.isfile(mj):
        try:
            manifest = load_json(mj)
        except (OSError, ValueError) as e:
            log("  ERROR: mod.json is not valid JSON: %s" % e)
            return None
        if not isinstance(manifest, dict):
            log("  ERROR: mod.json is not an object { ... }")
            return None
        log("  mod.json: %s" % ", ".join("%s=%r" % (k, v) for k, v in manifest.items() if k != "description"))
    else:
        log("  no mod.json: one is made for the package (fields from the defaults and the folder)")
    dp = find_defaults(mod_dir)
    if dp:
        try:
            defaults = load_json(dp)
        except (OSError, ValueError) as e:
            log("  ERROR: %s is not valid JSON: %s" % (dp, e))
            return None
        taken = []
        for k, v in defaults.items():
            if k.startswith("_") or k in NOT_DEFAULTED or k in manifest:
                continue
            if k in ("author", "maker", "authors") and any(a in manifest for a in ("author", "maker", "authors")):
                continue
            manifest[k] = v
            taken.append("%s=%r" % (k, v))
        log("  defaults from %s: %s" % (dp, ", ".join(taken) if taken else "nothing needed (mod.json has every field)"))
    else:
        log("  warning: no mod_defaults.json found (mods folder, build/windows/mods or mods/)")

    mod_id = manifest.get("id") or folder
    if clean_id(str(mod_id)) != mod_id:
        log("  id %r cleaned to %r" % (mod_id, clean_id(str(mod_id))))
        mod_id = clean_id(str(mod_id))
    if not mod_id:
        log("  ERROR: no usable id")
        return None
    if mod_id != folder:
        log("  note: id %r differs from the folder name %r: it installs as mods\\%s" % (mod_id, folder, mod_id))
    manifest["id"] = mod_id
    manifest.setdefault("name", folder.replace("_", " ").title())
    manifest.setdefault("dependencies", [])

    # the files
    files, refused, total = [], [], 0
    for dirpath, dirnames, filenames in os.walk(mod_dir):
        rel_dir = os.path.relpath(dirpath, mod_dir).replace("\\", "/")
        for d in list(dirnames):
            if d.startswith(".") or d.startswith("_"):
                log("  skipped folder %s (name starts with %s)" % ((rel_dir + "/" + d).lstrip("./"), d[0]))
                dirnames.remove(d)
        dirnames.sort()
        for fn in sorted(filenames):
            rel = fn if rel_dir == "." else rel_dir + "/" + fn
            if fn.startswith("."):
                log("  skipped %s (hidden file)" % rel)
                continue
            if rel.lower() == "mod.json":
                continue  # (written below, with the defaults)
            why = bad_path(rel) or bad_kind(rel) or other_game(os.path.join(dirpath, fn))
            size = os.path.getsize(os.path.join(dirpath, fn))
            if not why and size > MAX_FILE:
                why = "bigger than 64 MiB"
            if not why and rel.lower().endswith(".lua") and size > MAX_LUA:
                why = "a script bigger than 1 MiB"
            if why:
                refused.append((rel, why))
                continue
            total += size
            files.append((rel, os.path.join(dirpath, fn), size))
    for rel, why in refused:
        log("  %s %s: %s" % ("SKIPPED" if skip_bad else "NOT ALLOWED", rel, why))
    if refused and not skip_bad:
        log("  ERROR: %d file(s) the game would refuse (move them out, or pack with --skip-bad to leave them out)" % len(refused))
        return None
    names = {f[0].lower() for f in files}
    main = next((m for m in ("mod.lua", mod_id + ".lua", folder + ".lua") if m.lower() in names), None)
    if not main:
        log("  ERROR: no mod.lua (or %s.lua) in the folder" % mod_id)
        return None
    if main.lower() == folder.lower() + ".lua" and folder != mod_id and main.lower() != "mod.lua":
        log("  ERROR: the main file is %s but the id is %r: the game looks for mod.lua or %s.lua" % (main, mod_id, mod_id))
        return None
    if not manifest.get("description"):
        desc = header_comment(os.path.join(mod_dir, main))
        if desc:
            manifest["description"] = desc
            log("  description taken from the comment lines at the top of %s" % main)
    if len(files) + 1 > MAX_FILES or total > MAX_TOTAL:
        log("  ERROR: too big (%d files, %d bytes; limits %d files, 512 MiB)" % (len(files) + 1, total, MAX_FILES))
        return None
    if not manifest.get("version"):
        log("  warning: no version (mod.json or mod_defaults.json)")

    ordered = {k: manifest[k] for k in KEY_ORDER if k in manifest}
    ordered.update({k: v for k, v in manifest.items() if k not in ordered})
    mj_bytes = (json.dumps(ordered, indent=2, ensure_ascii=False) + "\n").encode("utf-8")

    version = str(manifest.get("version") or "0")
    out_name = "%s-%s.r2mod" % (mod_id, re.sub(r"[^0-9A-Za-z._-]", "_", version))
    os.makedirs(out_dir, exist_ok=True)
    out = os.path.join(out_dir, out_name)
    tmp = out + ".part"
    with zipfile.ZipFile(tmp, "w", compression=zipfile.ZIP_DEFLATED, compresslevel=9, allowZip64=False) as z:
        z.writestr(zipfile.ZipInfo("mod.json", date_time=datetime.datetime.now().timetuple()[:6]), mj_bytes,
                   compress_type=zipfile.ZIP_DEFLATED)
        log("  + mod.json (%d bytes, with the defaults)" % len(mj_bytes))
        for rel, path, size in files:
            z.write(path, rel)
            log("  + %s (%d bytes)" % (rel, size))
    os.replace(tmp, out)
    log("  OK: %s  (%s %s by %s, %d files, %d bytes unpacked, %d bytes packed)" % (
        out, manifest.get("name"), version, manifest.get("author", "?"), len(files) + 1, total + len(mj_bytes), os.path.getsize(out)))
    return out


# The missions pack's mod.lua (as the game's own export, mod_package.cpp kPackScript)
PACK_SCRIPT = """-- A missions pack exported by Red Two: each mission is a folder in levels\\\\ (level.json, scripts, assets),
-- listed in the Custom Missions room. A mission's own script, levels\\\\<folder>\\\\scripts\\\\mission.lua, returns a
-- function that runs when the mission starts.

events.on("level_start", function(lv)
    if lv.mod ~= mod.name then return end
    local ok, run = pcall(require, "levels." .. lv.folder .. ".scripts.mission")
    if not ok then return end  -- (no script)
    if type(run) == "function" then run(lv) end
end)
"""


def model_dirs():
    """where placed models are found outside a mission's folder (as the game looks: objects\\models next to the exe,
    then every mod's objects\\models)"""
    out = []
    for root in (os.path.join(REPO, "build", "windows"), REPO):
        d = os.path.join(root, "objects", "models")
        if os.path.isdir(d):
            out.append(d)
        mods = os.path.join(root, "mods")
        if os.path.isdir(mods):
            for m in sorted(os.listdir(mods)):
                d = os.path.join(mods, m, "objects", "models")
                if os.path.isdir(d):
                    out.append(d)
    return out


def pack_mission(level_dir, out_dir, skip_bad, pack_id=None, version=None):
    """one custom mission (a folder with level.json) -> a missions pack .r2mod holding only it"""
    level_dir = os.path.abspath(level_dir)
    folder = os.path.basename(level_dir.rstrip("\\/"))
    log("--- mission %s ---" % level_dir)
    lj = os.path.join(level_dir, "level.json")
    if not os.path.isfile(lj):
        log("  ERROR: no level.json in the folder")
        return None
    try:
        level = load_json(lj)
    except (OSError, ValueError) as e:
        log("  ERROR: level.json is not valid JSON: %s" % e)
        return None
    text = open(lj, encoding="utf-8-sig").read()
    tmp = tempfile.mkdtemp(prefix="r2mission_")
    try:
        pid = clean_id(pack_id or folder)
        stage = os.path.join(tmp, pid)
        shutil.copytree(level_dir, os.path.join(stage, "levels", folder),
                        ignore=shutil.ignore_patterns("_*", ".*"))
        objects = next((n for n in os.listdir(level_dir) if n.lower() == "objects" and os.path.isdir(os.path.join(level_dir, n))), "objects")
        for m in level.get("models") or []:
            name = m.get("model") if isinstance(m, dict) else None
            if not isinstance(name, str) or ":" in name:
                continue
            here = os.path.join(stage, "levels", folder, objects, "models")
            if os.path.isfile(os.path.join(here, name + ".glb")):
                continue
            src = next((d for d in model_dirs() if os.path.isfile(os.path.join(d, name + ".glb"))), None)
            if not src:
                log("  warning: placed model %r not found anywhere: the mission will miss it" % name)
                continue
            os.makedirs(here, exist_ok=True)
            for fn in os.listdir(src):
                stem = os.path.splitext(fn)[0]
                if stem == name or stem.startswith(name + "_"):
                    shutil.copy2(os.path.join(src, fn), os.path.join(here, fn))
                    log("  + model file %s (from %s)" % (fn, src))
        manifest = {
            "name": level.get("name") or folder.replace("_", " ").title(),
            "id": pid,
            "type": "missions",
            "version": version or "1.0.0",
            "description": level.get("description") or "",
            "dependencies": [],
        }
        if level.get("author"):
            manifest["author"] = level["author"]
        if '"rs:' in text:
            manifest["needs"] = ["rebel_strike"]
        with open(os.path.join(stage, "mod.json"), "w", encoding="utf-8", newline="\n") as f:
            f.write(json.dumps(manifest, indent=2, ensure_ascii=False) + "\n")
        with open(os.path.join(stage, "mod.lua"), "w", encoding="utf-8", newline="\n") as f:
            f.write(PACK_SCRIPT)
        thumb = os.path.join(level_dir, "thumbnail.png")
        if os.path.isfile(thumb):
            shutil.copy2(thumb, os.path.join(stage, "thumbnail.png"))
        return pack(stage, out_dir, skip_bad)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def check(path):
    """the game's checks (mod_package.cpp examine), in Python"""
    log("--- checking %s ---" % path)
    try:
        z = zipfile.ZipFile(path)
    except (OSError, zipfile.BadZipFile) as e:
        log("  REFUSED: not a zip file (%s)" % e)
        return False
    infos = z.infolist()
    names = [i.filename.replace("\\", "/") for i in infos]
    top = ""
    if "mod.json" not in [n.lower() for n in names] and names and "/" in names[0]:
        top = names[0].split("/", 1)[0] + "/"
        if not all(n.startswith(top) for n in names):
            top = ""
        elif top:
            log("  everything inside one top folder %r: taken off" % top)
    seen, total, ok = set(), 0, True
    for i, n in zip(infos, names):
        n = n[len(top):]
        if not n or n.endswith("/"):
            continue
        why = bad_path(n) or bad_kind(n)
        if not why and i.flag_bits & 1:
            why = "encrypted"
        if not why and i.compress_type not in (0, 8):
            why = "compression method %d" % i.compress_type
        if not why and n.lower() in seen:
            why = "in the package twice"
        if not why and i.file_size > MAX_FILE:
            why = "bigger than 64 MiB"
        if not why and n.lower().endswith(".lua") and i.file_size > MAX_LUA:
            why = "a script bigger than 1 MiB"
        if why:
            log("  REFUSED: %s: %s" % (n, why))
            ok = False
            continue
        seen.add(n.lower())
        total += i.file_size
        log("  file %-40s %10d bytes  crc %08x" % (n, i.file_size, i.CRC))
    bad = z.testzip()
    if bad:
        log("  REFUSED: %s is damaged (CRC)" % bad)
        ok = False
    if "mod.json" not in seen:
        log("  REFUSED: no mod.json at the top")
        return False
    try:
        mj = next(i for i, n in zip(infos, names) if n[len(top):].lower() == "mod.json")
        m = json.loads(z.read(mj).decode("utf-8-sig"))
    except ValueError as e:
        log("  REFUSED: mod.json is not valid JSON: %s" % e)
        return False
    mod_id = clean_id(str(m.get("id", "")))
    log("  mod.json: %s" % ", ".join("%s=%r" % (k, v) for k, v in m.items() if k != "description"))
    if not any(x in seen for x in ("mod.lua", (mod_id + ".lua").lower())):
        log("  REFUSED: no mod.lua (or %s.lua)" % mod_id)
        ok = False
    if total > MAX_TOTAL or len(seen) > MAX_FILES:
        log("  REFUSED: too big")
        ok = False
    log("  %s (%d files, %d bytes unpacked)" % ("OK: the game would install it" if ok else "the game would NOT install it", len(seen), total))
    return ok


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("paths", nargs="*", help="mod folders to pack, or .r2mod files to check")
    ap.add_argument("--all", action="store_true", help="pack every mod in build/windows/mods (else mods/)")
    ap.add_argument("--check", action="append", default=[], help="check a .r2mod (can repeat)")
    ap.add_argument("--out", default=os.path.join(REPO, "build", "r2mod"), help="where packages go (default build/r2mod)")
    ap.add_argument("--mission", action="append", default=[], help="a custom mission's folder (with level.json): packed alone as a missions pack (can repeat)")
    ap.add_argument("--id", help="with --mission: the pack's id (default: the mission's folder name)")
    ap.add_argument("--version", help="with --mission: the pack's version (default 1.0.0)")
    ap.add_argument("--skip-bad", action="store_true", help="leave out files the game would refuse instead of stopping")
    a = ap.parse_args()

    folders = []
    checks = list(a.check)
    for p in a.paths:
        (checks if p.lower().endswith(".r2mod") else folders).append(p)
    if a.all:
        root = os.path.join(REPO, "build", "windows", "mods")
        if not os.path.isdir(root):
            root = os.path.join(REPO, "mods")
        for d in sorted(os.listdir(root)):
            full = os.path.join(root, d)
            if os.path.isdir(full) and not d.startswith(("_", ".")):
                folders.append(full)
    if not folders and not checks and not a.mission:
        ap.print_help()
        return 2
    log("=== pack_r2mod %s ===" % " ".join(sys.argv[1:]))
    made, failed = [], []
    for f in folders:
        out = pack(f, a.out, a.skip_bad)
        (made if out else failed).append(out or f)
    for m in a.mission:
        out = pack_mission(m, a.out, a.skip_bad, a.id, a.version)
        (made if out else failed).append(out or m)
    for c in checks:
        (made if check(c) else failed).append(c)
    log("=== %d ok, %d failed ===" % (len(made), len(failed)))
    for m in made:
        log("  ok      %s" % m)
    for m in failed:
        log("  FAILED  %s" % m)
    if made and (folders or a.mission):
        log("Install: drop a .r2mod in build\\windows\\mods (or <user folder>\\mods); the MODS page or the next start installs it.")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
