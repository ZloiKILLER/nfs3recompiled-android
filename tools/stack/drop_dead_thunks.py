"""Thunks the linker finds nobody refers to, deleted from the sources.

python tools/stack/drop_dead_thunks.py GC_PAIRS [--keep NAME ...] [--dry]

GC_PAIRS: the linker's --print-gc-sections list, mangled and demangled side by side (tab), from a
link with every symbol hidden but SDL_main/Java_/SDL_ (the registry, disassembly/nfs3hp.cpp, holds
every thunk that can still be called by address).  A thunk is a function
`nfs::u32 f(nfs::App*, nfs::ThreadState&, nfs::Args&)`.  Its definition goes (with the comment right
above it), and its declarations: in the headers, and nfs3hp.h's `namespace .. { decl; }  // 0x..`.
A short name defined as a thunk more than once is left (which one is dead is not plain).
"""
import collections, glob, os, re, sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'src', 'nfs3hp')
pairs = sys.argv[1]
keep = set()
if '--keep' in sys.argv:
    keep = set(sys.argv[sys.argv.index('--keep') + 1:])
DRY = '--dry' in sys.argv
dead = set()
for line in open(pairs, encoding='utf-8', errors='replace'):
    parts = line.rstrip('\n').split('\t')
    if len(parts) == 2 and parts[1].endswith('(nfs::App*, nfs::ThreadState&, nfs::Args&)'):
        dead.add(parts[1].split('(')[0].rpartition('::')[2])
dead -= keep
files = sorted(glob.glob(os.path.join(ROOT, '*.cpp')) + glob.glob(os.path.join(ROOT, '*.h')) +
               glob.glob(os.path.join(ROOT, 'disassembly', '*.h')))
text = {f: open(f, encoding='utf-8', newline='').read() for f in files}
SIG = r'(?:nfs::)?u32 ((?:\w+::)*)(\w+)\((?:nfs::)?App\*\s*\w*,\s*(?:nfs::)?ThreadState&\s*\w*,\s*(?:nfs::)?Args&\s*\w*\)'
defrx = re.compile(r'(?m)^' + SIG + r'[ \t]*(?://[^\n]*)?\r?\n\{')
declrx = re.compile(r'(?m)^[ \t]*' + SIG + r';[^\n]*\r?\n')
nsdeclrx = re.compile(r'(?m)^[ \t]*(?:namespace \w+ \{ )+' + SIG + r';(?: \})+[^\n]*\r?\n')


def block_end(s, i):
    depth, j, n = 0, i, len(s)
    while j < n:
        if s.startswith('//', j):
            j = s.find('\n', j)
            j = n if j < 0 else j
            continue
        if s.startswith('/*', j):
            j = s.find('*/', j) + 2
            continue
        c = s[j]
        if c in '"\'':
            q = c
            j += 1
            while j < n and s[j] != q:
                j += 2 if s[j] == '\\' else 1
            j += 1
            continue
        if c == '{':
            depth += 1
        elif c == '}':
            depth -= 1
            if depth == 0:
                return j + 1
        j += 1
    raise ValueError('unbalanced')


defs = collections.defaultdict(list)
for f, s in text.items():
    for m in defrx.finditer(s):
        defs[m.group(2)].append((f, m.start(), block_end(s, m.end() - 1)))
gone = {n for n in dead if len(defs.get(n, [])) == 1}
stats = collections.Counter(dead=len(dead), single=len(gone), several=len([n for n in dead if len(defs.get(n, [])) > 1]),
                            none=len([n for n in dead if not defs.get(n)]))
for f, s in text.items():
    spans = []
    for n in gone:
        for df, a, b in defs[n]:
            if df != f:
                continue
            pre = s[:a]
            cm = re.search(r'(?s)(/\*(?:(?!\*/).)*\*/\r?\n|(?://[^\n]*\n)+)$', pre)
            if cm and cm.group(0).count('\n') <= 6:
                a = cm.start()
            eol = '\r\n' if s[b:b + 2] == '\r\n' else ('\n' if s[b:b + 1] == '\n' else '')
            b += len(eol)
            if eol and s[b:b + len(eol)] == eol and s[a - len(eol):a] == eol:
                b += len(eol)
            spans.append((a, b))
    for a, b in sorted(spans, reverse=True):
        s = s[:a] + s[b:]
        stats['definitions'] += 1
    for rx in (declrx, nsdeclrx):
        def drop(m):
            if m.group(2) in gone:
                stats['declarations'] += 1
                return ''
            return m.group(0)
        s = rx.sub(drop, s)
    if s != text[f] and not DRY:
        open(f, 'w', encoding='utf-8', newline='').write(s)
print(dict(stats))
