"""API 2.0 check: every ns.name a Lua file uses must be a registered (C++) or Lua-defined function/field.
usage: api2_check.py <tree root> map.tsv"""
import re, os, sys
sys.path.insert(0, os.path.dirname(__file__))
from api2_migrate import table_defs, load_map
root, mapf = sys.argv[1], sys.argv[2]
NS = set('ai bombard camera cheats config control crash cutscene data debris editor env events fx game games glow group hangarbay hud input lander lang level light menu mission missions modfile music nav nodes options path pause placed player playable_crafts profile rl rs rs1 settings sfx sky startscreen stats storage terrain timer trigger ui voice walker weapon wingmen world extras cargo crafts objects levels'.split())
known = set()
def add_cpp(s):
    defs = table_defs(s)
    for m in re.finditer(r'\b(\w+)\["([a-z_0-9]+)"\]\s*=(?!=)', s):
        best = None
        for p, v, ns in defs:
            if v == m.group(1) and p < m.start(): best = ns
        if best: known.add(best + '.' + m.group(2))
    for m in re.finditer(r'apiTable\([^,]+,\s*"(\w+)"\)\["([a-z_0-9]+)"\]', s): known.add(m.group(1) + '.' + m.group(2))
    for m in re.finditer(r'getSet\((\w+),\s*"([a-z_0-9]+)"', s):
        best = None
        for p, v, ns in defs:
            if v == m.group(1) and p < m.start(): best = ns
        if best: known.add(best + '.get_' + m.group(2)); known.add(best + '.set_' + m.group(2))
    for m in re.finditer(r'\bsfx\["(\w+)"\]', s): known.add('sfx.' + m.group(1))
    # data.* store functions (lua_profile addStoreFunctions)
    for f in 'get set remove keys clear save pilot read_file write_file'.split(): known.add('data.' + f)
    known.update({'crafts.list', 'objects.name', 'crafts.lua_name'})
def add_lua(s):
    for m in re.finditer(r'function\s+([a-z_]+)\.([a-z_0-9]+)\s*\(', s): known.add(m.group(1) + '.' + m.group(2))
    for m in re.finditer(r'(?<![\w.])([a-z_]+)\.([a-z_0-9]+)\s*=\s*', s): known.add(m.group(1) + '.' + m.group(2))
files = []
for dp, _, fs in os.walk(root):
    for f in fs:
        p = os.path.join(dp, f)
        if f.endswith(('.cpp', '.h')):
            t = open(p, encoding='utf-8', errors='replace').read(); add_cpp(t)
            for m in re.finditer(r'R"(\w*)\((.*?)\)\1"', t, re.S): add_lua(m.group(2))
        if f.endswith('.lua'): s = open(p, encoding='utf-8').read(); add_lua(s); files.append((p, s))
# constants tables: their entries are UPPER_CASE / lookups; allow
old = {o for o, n, m in load_map(mapf) if not o.endswith('.*') and (m in ('r', 'x', 'c') and o != n)}
old |= {o.replace('.', '.') for o in []}
bad = 0
for p, s in files:
    code = re.sub(r'--\[\[.*?\]\]|--[^\n]*', lambda m: ' ' * len(m.group(0)), s, flags=re.S)
    code = re.sub(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])*\'', lambda m: '""', code)
    for m in re.finditer(r'(?<![\w.:])([a-z_]+)\.([a-z_][a-z_0-9]*)\b', code):
        ns, name = m.group(1), m.group(2)
        full = ns + '.' + name
        if ns not in NS: continue
        if re.search(r'local\s+(\w+\s*,\s*)*' + ns + r'\b', code) or re.search(r'function\s*\w*[.:]?\w*\s*\([^)]*\b' + ns + r'\b', code): continue
        line = code.count('\n', 0, m.start()) + 1
        if full in old and full not in known:
            print(f'OLD   {os.path.relpath(p, root)}:{line}: {full}'); bad += 1
        elif full not in known:
            print(f'UNKNOWN {os.path.relpath(p, root)}:{line}: {full}'); bad += 1
print(f'{bad} problem(s), {len(files)} Lua files, {len(known)} known names')
