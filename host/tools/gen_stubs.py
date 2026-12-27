#!/usr/bin/env python3
"""Generate a C++ file of do-nothing definitions for the given symbols, taking each prototype from the
headers under the given include roots.  Used for the headless GX/CARD/net layers of melee_host32.

  gen_stubs.py --out FILE --roots ROOT[,ROOT..] --include HDR[,HDR..] --symbols FILE
               [--ret-default EXPR] [--override NAME=EXPR ...] [--count-id] [--counter FUNC]

--count-id emits `host_gx_count(<index>)` first in every body and a name table (GX statistics).
Symbols that are not found are listed on stderr and written to FILE.missing.

The symbols file may carry, so a regeneration keeps them (no hand edits in the output):
  NAME weak              the stub is __attribute__((weak)) (a real definition elsewhere wins at link time)
  NAME [weak] { BODY }   this body instead of the do-nothing one
  ... /* note */         a trailing comment copied after the definition
  %header <stdlib.h>     an #include emitted before everything else
  %prelude TEXT          a line emitted verbatim at the top of the extern "C" block
--weak NAME does the same as `NAME weak` from the command line."""
import argparse, os, re, sys

def strip(src):
    src = re.sub(r'/\*.*?\*/', ' ', src, flags=re.S)
    src = re.sub(r'//[^\n]*', ' ', src)
    out = []
    for line in src.split('\n'):
        if line.lstrip().startswith('#'):
            out.append('')   # preprocessor line (continuations ignored; headers here do not use them for protos)
        else:
            out.append(line)
    return re.sub(r'extern\s+"C"\s*\{', ' ', '\n'.join(out))

def statements(src):
    # split on ';' and braces at depth 0 so struct bodies/inline functions are dropped
    stmts, cur, depth = [], [], 0
    for ch in src:
        if ch == '{':
            if depth == 0:
                cur.append(' ')
            depth += 1
        elif ch == '}':
            if depth == 0:
                cur = []   # stray closer of an 'extern "C"' block
                continue
            depth -= 1
            if depth == 0:
                stmts.append(''.join(cur)); cur = []
        elif ch == ';' and depth == 0:
            stmts.append(''.join(cur)); cur = []
        elif depth == 0:
            cur.append(ch)
    return stmts

def split_args(a):
    parts, depth, cur = [], 0, ''
    for ch in a:
        if ch == '(':
            depth += 1
        if ch == ')':
            depth -= 1
        if ch == ',' and depth == 0:
            parts.append(cur); cur = ''
        else:
            cur += ch
    if cur.strip():
        parts.append(cur)
    return [p.strip() for p in parts]

def name_param(p, i):
    """Give a parameter a name (unnamed parameters are fine in C++ but we avoid -Wunused noise)."""
    return p

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True)
    ap.add_argument('--roots', required=True)
    ap.add_argument('--include', required=True)
    ap.add_argument('--symbols', required=True)
    ap.add_argument('--ret-default', default=None)
    ap.add_argument('--override', action='append', default=[])
    ap.add_argument('--count-id', action='store_true')
    ap.add_argument('--table', default='host_gx_names')
    ap.add_argument('--wrap', action='store_true', help='emit __wrap_NAME forwarding to __real_NAME (ld --wrap) instead of stubs')
    ap.add_argument('--hook', action='append', default=[], help='NAME=FUNC: with --wrap call FUNC() before forwarding NAME')
    ap.add_argument('--weak', action='append', default=[], help='NAME: emit the stub as __attribute__((weak))')
    a = ap.parse_args()
    want, spec, headers, prelude = [], {}, [], []
    for raw in open(a.symbols):
        st = raw.strip()
        if not st or st.startswith('#'):
            continue
        if st.startswith('%header '):
            headers.append(st[len('%header '):].strip()); continue
        if st.startswith('%prelude '):
            prelude.append(st[len('%prelude '):]); continue
        parts = st.split(None, 1)
        name, rest = parts[0], (parts[1].strip() if len(parts) > 1 else '')
        weak = False
        if rest == 'weak' or rest.startswith('weak ') or rest.startswith('weak{'):
            weak, rest = True, rest[4:].strip()
        body = None
        if rest.startswith('{'):
            depth = 0
            for i, ch in enumerate(rest):
                depth += ch == '{'
                depth -= ch == '}'
                if depth == 0:
                    body, rest = rest[:i + 1], rest[i + 1:].strip()
                    break
            else:
                sys.exit('%s: unbalanced body for %s' % (a.symbols, name))
        want.append(name)
        spec[name] = (weak or name in a.weak, body, rest)
    for n in a.weak:
        if n in spec:
            spec[n] = (True,) + spec[n][1:]
    want_set = set(want)
    ov = {}
    for o in a.override:
        k, v = o.split('=', 1)
        ov[k] = v
    protos = {}
    roots = a.roots.split(',')
    for root in roots:
        for dp, dn, fn in os.walk(root):
            for f in fn:
                if not f.endswith('.h'):
                    continue
                try:
                    src = strip(open(os.path.join(dp, f), errors='replace').read())
                except OSError:
                    continue
                for st in statements(src):
                    st = ' '.join(st.split())
                    m = re.match(r'^(?:extern\s+)?(?:static\s+)?(?:inline\s+)?(?P<ret>[A-Za-z_][\w\s\*]*?)\s*\b(?P<name>[A-Za-z_]\w*)\s*\((?P<args>.*)\)\s*(?:__attribute__\s*\(\(.*\)\))?$', st)
                    if not m or m.group('name') not in want_set:
                        continue
                    ret = m.group('ret').strip()
                    if ret.endswith('typedef') or ret.startswith('typedef') or '=' in ret:
                        continue
                    if m.group('name') not in protos:
                        protos[m.group('name')] = (ret, m.group('args').strip())
    missing = [n for n in want if n not in protos]
    out = []
    for h in headers:
        out.append('#include %s' % h)
    out.append('// GENERATED by host/tools/gen_stubs.py - do not edit; regenerate instead.')
    for inc in a.include.split(','):
        out.append('#include <%s>' % inc)
    out.append('#include <stdint.h>')
    if a.count_id:
        out.append('extern "C" void host_gx_count(unsigned id);')
    out.append('extern "C" {')
    out.extend(prelude)
    if a.wrap:
        out.append('void host_gx_note_draw(void); void host_gx_note_copy(void);')
    names = []
    for n in want:
        if n not in protos:
            continue
        ret, args = protos[n]
        if args in ('', 'void'):
            plist = 'void'
        else:
            plist = args
        if a.wrap:
            # name every parameter aN, forward them to __real_NAME
            plist_n, call = [], []
            ok = True
            for i, prm in enumerate([] if plist == 'void' else split_args(plist)):
                if '(' in prm:
                    ok = False; break
                m = re.match(r'^(.*?)(\w+)((?:\s*\[[^\]]*\])*)$', prm)
                if not m or not m.group(1).strip():
                    plist_n.append('%s a%d' % (prm, i))       # unnamed parameter
                else:
                    plist_n.append('%s a%d%s' % (m.group(1), i, m.group(3)))
                call.append('a%d' % i)
            if not ok:
                sys.stderr.write('wrap: cannot wrap %s (function-pointer parameter)\n' % n); continue
            pl = ', '.join(plist_n) if plist_n else 'void'
            hk = ''.join('%s(); ' % h.split('=', 1)[1] for h in a.hook if h.split('=', 1)[0] == n)
            cnt = 'host_gx_count(%d); ' % len(names) if a.count_id else ''
            out.append('extern "C" %s __real_%s(%s);' % (ret, n, pl))
            out.append('%s __wrap_%s(%s) { %s%s%s__real_%s(%s); }' % (ret, n, pl, cnt, hk, '' if ret == 'void' else 'return ', n, ', '.join(call)))
            names.append(n)
            continue
        body = ''
        if a.count_id:
            body += 'host_gx_count(%d); ' % len(names)
        names.append(n)
        if ret == 'void':
            retline = ''
        else:
            expr = ov.get(n)
            if expr is None and a.ret_default is not None and ret in ('s32', 'int'):
                expr = a.ret_default
            if expr is not None:
                retline = 'return (%s)(%s);' % (ret, expr)
            else:
                retline = '%s r{}; return r;' % ret
        weak, custom, note = spec.get(n, (False, None, ''))
        attr = '__attribute__((weak)) ' if weak else ''
        code = custom if custom is not None else '{ %s%s }' % (body, retline)
        out.append('%s%s %s(%s) %s%s' % (attr, ret, n, plist, code, ('   ' + note) if note else ''))
    out.append('}')
    if a.count_id and not a.wrap:
        out.append('extern "C" const char* const %s[] = {%s};' % (a.table, ','.join('"%s"' % n for n in names)))
        out.append('extern "C" const unsigned %s_count = %d;' % (a.table, len(names)))
    open(a.out, 'w').write('\n'.join(out) + '\n')
    if missing:
        sys.stderr.write('not found in headers: %s\n' % ' '.join(missing))
        open(a.out + '.missing', 'w').write('\n'.join(missing) + '\n')
    else:
        try:
            os.remove(a.out + '.missing')
        except OSError:
            pass
    sys.stderr.write('%d stubs, %d missing\n' % (len(names), len(missing)))

main()
