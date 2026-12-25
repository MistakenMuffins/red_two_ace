# Checks the language files (src/runtime/lang.h): every key the code asks for is in English.
#   python tools\check_lang.py            the source folders (menus, mods, leveleditor, src\runtime)
#   python tools\check_lang.py -v         also each language's keys that English lacks or that are untranslated
# Lua: lang.get("KEY" ...) looks in its own folder's text\en.lua (mods\<mod>, leveleditor\<tool>, menus), then in
# leveleditor\_lib\text. C++: lang::text("KEY") in menus\text; edText("KEY") (the level editor) in leveleditor\level_editor\text.
# The game's own keys (FrntEnd_...) take their English from the disc. Keys built at run time (lang.get("MISSION_" .. n)) cannot be checked and are skipped.
import os
import re
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LANGS = ["en", "es", "fr", "de", "it", "pt"]
KEY_RE = re.compile(r'^\s*(?:(\w+)|\[\s*"([^"]+)"\s*\])\s*=', re.M)
LUA_GET = re.compile(r'\blang\.get\(\s*"([^"]+)"\s*([,)])')
CPP_TEXT = re.compile(r'\blang::text\(\s*"([^"]+)"')
CPP_ED = re.compile(r'\bedText\(\s*"([^"]+)"')


def keys_of(path):
    if not os.path.isfile(path):
        return None
    with open(path, encoding="utf-8-sig") as f:
        return set(a or b for a, b in KEY_RE.findall(f.read()))


def text_dir(rel):
    parts = rel.replace("\\", "/").split("/")
    if parts[0] == "menus":
        return "menus"
    if parts[0] in ("mods", "leveleditor") and len(parts) > 2:
        return parts[0] + "/" + parts[1]
    return None


def main():
    verbose = "-v" in sys.argv
    lib = keys_of(os.path.join(ROOT, "leveleditor/_lib/text/en.lua")) or set()
    cache = {}
    problems = 0

    def en(d):
        if d not in cache:
            cache[d] = keys_of(os.path.join(ROOT, d, "text", "en.lua"))
        return cache[d]

    def check(rel, line, d, key):
        nonlocal problems
        if key.endswith("_"):
            return  # (a prefix the code completes at run time)
        have = en(d) or set()
        if key not in have and key not in lib:
            problems += 1
            print(f"{rel}:{line}: {key} is not in {d}/text/en.lua")

    for top in ("menus", "mods", "leveleditor"):
        for base, dirs, files in os.walk(os.path.join(ROOT, top)):
            dirs[:] = [x for x in dirs if x not in ("_retired", "_packages", "text")]
            for name in files:
                if not name.endswith(".lua"):
                    continue
                p = os.path.join(base, name)
                rel = os.path.relpath(p, ROOT).replace("\\", "/")
                d = text_dir(rel)
                with open(p, encoding="utf-8", errors="replace") as f:
                    for n, s in enumerate(f, 1):
                        if s.lstrip().startswith("--"):
                            continue
                        for key, _ in LUA_GET.findall(s):
                            if d == "leveleditor/_lib":
                                if key not in lib:
                                    problems += 1
                                    print(f"{rel}:{n}: {key} is not in leveleditor/_lib/text/en.lua")
                            elif d:
                                check(rel, n, d, key)
    for base, dirs, files in os.walk(os.path.join(ROOT, "src/runtime")):
        for name in files:
            if not name.endswith((".cpp", ".h")):
                continue
            p = os.path.join(base, name)
            rel = os.path.relpath(p, ROOT).replace("\\", "/")
            with open(p, encoding="utf-8", errors="replace") as f:
                for n, s in enumerate(f, 1):
                    if s.lstrip().startswith("//"):
                        continue
                    for key in CPP_TEXT.findall(s):
                        check(rel, n, "menus", key)
                    for key in CPP_ED.findall(s):
                        check(rel, n, "leveleditor/level_editor", key)

    # every text folder: the other languages against English
    for top in ("menus", "mods", "leveleditor"):
        for base, dirs, files in os.walk(os.path.join(ROOT, top)):
            dirs[:] = [x for x in dirs if x not in ("_retired", "_packages")]
            if os.path.basename(base) != "text":
                continue
            rel = os.path.relpath(base, ROOT).replace("\\", "/")
            english = keys_of(os.path.join(base, "en.lua"))
            if english is None:
                problems += 1
                print(f"{rel}: no en.lua (English is the base)")
                continue
            for code in LANGS[1:]:
                k = keys_of(os.path.join(base, code + ".lua"))
                if k is None:
                    if verbose:
                        print(f"{rel}/{code}.lua: none ({len(english)} texts show in English)")
                    continue
                extra = {x for x in k - english if not x.startswith("FrntEnd_")}  # (the disc's own keys: English from the disc)
                todo = english - k
                if extra:
                    print(f"{rel}/{code}.lua: keys English lacks: {', '.join(sorted(extra))}")
                if verbose and todo:
                    print(f"{rel}/{code}.lua: {len(todo)} untranslated")
    print(f"{problems} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
