"""API 2.0 migration: applies map.tsv to C++ registrations, C++ strings/comments, Lua and Markdown.
usage: api2_migrate.py map.tsv <tree root> [--docs file.md ...]"""
import re, sys, os

def load_map(p):
    m = []
    for line in open(p, encoding='utf-8'):
        if not line.strip() or line.startswith('#'): continue
        old, new, mode = line.rstrip('\n').split('\t')[:3]
        m.append((old, new, mode))
    return m

def stmt_end(s, i):
    """index just past the ';' ending the statement whose '=' is at/after i (bracket aware, skips strings/raw strings/comments)"""
    depth = 0; n = len(s)
    while i < n:
        c = s[i]
        if s.startswith('R"', i) and (i == 0 or not (s[i-1].isalnum() or s[i-1] == '_')):
            j = s.index('(', i); delim = s[i+2:j]; e = s.index(')' + delim + '"', j); i = e + len(delim) + 2; continue
        if c == '"' or c == "'":
            q = c; i += 1
            while s[i] != q:
                i += 2 if s[i] == '\\' else 1
            i += 1; continue
        if s.startswith('//', i): i = s.index('\n', i); continue
        if s.startswith('/*', i): i = s.index('*/', i) + 2; continue
        if c in '([{': depth += 1
        elif c in ')]}': depth -= 1
        elif c == ';' and depth == 0: return i + 1
        i += 1
    raise ValueError('no end')

def table_defs(s):
    defs = []
    for m in re.finditer(r'sol::table\s+(\w+)\s*=\s*([^;]*);', s):
        named = re.search(r'create_named_table\("(\w+)"\)|lua\["(\w+)"\]|apiTable\([^,]+,\s*"(\w+)"\)', m.group(2))
        defs.append((m.start(), m.group(1), (named.group(1) or named.group(2) or named.group(3)) if named else None))
    return defs

def ns_of(defs, var, pos):
    best = None
    for p, v, ns in defs:
        if v == var and p < pos: best = ns
    return best

def cpp_regs(s, ns, name):
    """[(start of VAR, VAR, index after =)] for registrations of ns.name"""
    out = []; defs = table_defs(s)
    for m in re.finditer(r'\b(\w+)\["' + re.escape(name) + r'"\]\s*=(?!=)', s):
        if ns_of(defs, m.group(1), m.start()) == ns: out.append((m.start(), m.group(1), m.end()))
    return out

def apply_cpp_regs(s, mp, log, fname):
    for old, new, mode in mp:
        if mode == 'c' or old.endswith('.*'): continue
        ons, oname = old.split('.')
        regs = cpp_regs(s, ons, oname)
        for start, var, eq in reversed(regs):
            end = stmt_end(s, eq)
            expr = s[eq:end-1]
            if mode == 'x':
                ls = s.rfind('\n', 0, start) + 1
                s = s[:ls] + s[end:].lstrip(' ').lstrip('\n') if s[ls:start].strip() == '' else s[:start] + s[end:]
                log.append(f'{fname}: removed {old}')
                continue
            if mode == 'gs':
                s = s[:start] + f'::rt::lua::getSet({var}, "{oname}",{expr});' + s[end:]
                log.append(f'{fname}: {old} -> get_{oname} / set_{oname}')
                continue
            nns, nname = new.split('.')
            target = f'{var}["{nname}"]' if nns == ons else f'::rt::lua::apiTable({var}.lua_state(), "{nns}")["{nname}"]'
            s = s[:start] + target + ' =' + s[eq:]
            log.append(f'{fname}: {old} -> {new}')
    return s

def token_map(mp):
    out = []
    for old, new, mode in mp:
        if old.endswith('.*'): continue
        if mode == 'gs':
            continue  # call sites need get_/set_ by arguments: Lua side handled in lua_gs
        if mode == 'x': continue
        out.append((old, new))
    return out

def replace_tokens(text, pairs):
    for old, new in pairs:
        text = re.sub(r'(?<![\w.:])' + re.escape(old) + r'\b(?!\s*=[^=])', new, text)
    return text

def cpp_text_regions(s, fn):
    """apply fn to string literals and comments only"""
    out = []; i = 0; n = len(s); last = 0
    while i < n:
        if s.startswith('R"', i) and (i == 0 or not (s[i-1].isalnum() or s[i-1] == '_')):
            j = s.index('(', i); delim = s[i+2:j]; e = s.index(')' + delim + '"', j) + len(delim) + 2
            out.append(s[last:i]); out.append(fn(s[i:e])); i = last = e; continue
        if s[i] == '"':
            j = i + 1
            while s[j] != '"': j += 2 if s[j] == '\\' else 1
            out.append(s[last:i]); out.append(fn(s[i:j+1])); i = last = j + 1; continue
        if s[i] == "'":
            j = i + 1
            while s[j] != "'": j += 2 if s[j] == '\\' else 1
            i = j + 1; continue
        if s.startswith('//', i):
            j = s.find('\n', i); j = n if j < 0 else j
            out.append(s[last:i]); out.append(fn(s[i:j])); i = last = j; continue
        if s.startswith('/*', i):
            j = s.index('*/', i) + 2
            out.append(s[last:i]); out.append(fn(s[i:j])); i = last = j; continue
        i += 1
    out.append(s[last:])
    return ''.join(out)

def lua_gs(text, mp):
    """x.f(args) for a gs function: no arguments beyond the required ones -> get_f, else set_f.
    Required argument counts come from GS_ARGS."""
    for old, new, mode in mp:
        if mode != 'gs': continue
        req = GS_ARGS.get(old, 0)
        pat = re.compile(r'(?<![\w.:])' + re.escape(old) + r'\s*\(')
        pos = 0; res = []
        while True:
            m = pat.search(text, pos)
            if not m: res.append(text[pos:]); break
            # find args
            i = m.end(); depth = 1; j = i
            try:
                while depth:
                    c = text[j]
                    if c in '([{': depth += 1
                    elif c in ')]}': depth -= 1
                    elif c in '"\'':
                        q = c; j += 1
                        while text[j] != q and text[j] != '\n': j += 2 if text[j] == '\\' else 1
                    j += 1
            except IndexError:
                UNSURE.append(text[m.start():m.start()+60]); res.append(text[pos:m.end()]); pos = m.end(); continue
            args = text[i:j-1]
            nargs = 0 if not args.strip() else split_args_count(args)
            ns, name = old.split('.')
            fn = ('get_' if nargs <= req else 'set_') + name
            res.append(text[pos:m.start()] + ns + '.' + fn + text[m.start()+len(old):m.end()])
            pos = m.end()
        text = ''.join(res)
        # bare references (passing the function) -> set_
        text = re.sub(r'(?<![\w.:])' + re.escape(old) + r'\b(?!\s*\()', old.split('.')[0] + '.' + BARE + old.split('.')[1], text)
    return text

def split_args_count(a):
    depth = 0; n = 1; i = 0
    while i < len(a):
        c = a[i]
        if c in '([{': depth += 1
        elif c in ')]}': depth -= 1
        elif c in '"\'':
            q = c; i += 1
            while a[i] != q: i += 2 if a[i] == '\\' else 1
        elif c == ',' and depth == 0: n += 1
        i += 1
    return n

GS_ARGS = {'world.team': 1}
EXTRA = [('storage.' + f, 'data.' + f) for f in ('get', 'set', 'remove', 'keys', 'clear', 'save', 'pilot')]
BARE = 'set_'
UNSURE = []

if __name__ == '__main__':
    mp = load_map(sys.argv[1])
    root = sys.argv[2]
    log = []
    pairs = token_map(mp) + EXTRA
    for dp, _, fs in os.walk(root):
        for f in fs:
            p = os.path.join(dp, f)
            if f.endswith(('.cpp', '.h')):
                s = open(p, encoding='utf-8', newline='').read(); o = s
                s = apply_cpp_regs(s, mp, log, os.path.relpath(p, root))
                s = cpp_text_regions(s, lambda t: lua_gs(replace_tokens(t, pairs), mp))
                if s != o: open(p, 'w', encoding='utf-8', newline='').write(s); log.append(f'{os.path.relpath(p, root)}: written')
            elif f.endswith('.lua') or f.endswith('.md'):
                BARE = 'get_' if f.endswith('.md') else 'set_'
                s = open(p, encoding='utf-8', newline='').read(); o = s
                s = lua_gs(replace_tokens(s, pairs), mp)
                if s != o: open(p, 'w', encoding='utf-8', newline='').write(s); log.append(f'{os.path.relpath(p, root)}: written')
    print('\n'.join(log))
    for u in UNSURE: print('UNSURE', repr(u))
