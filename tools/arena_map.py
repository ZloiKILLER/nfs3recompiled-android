#!/usr/bin/env python3
"""The data map for moving the game's memory out of the arena.

  python tools/arena_map.py static [--out report.md]
  python tools/arena_map.py stores [--out report.md]
  python tools/arena_map.py runtime snap1.bin [snap2.bin ...] [--lib libmain.so] [--target 6fbb40:6fdc30] [--out report.md]

static: every address of the game's data the port's code names (a hex constant in the data sections:
nfs3.exe's DGROUP and BSS, eacsnd's and voodoo2a's data), grouped into variables -- a named constant
(kName = 0x...) starts one, the addresses after it up to the next name belong to it -- with the files that
name each.  A variable named by one file only is one that file can own.

stores: the code's stores whose value is a data address (a constant of the data, maybe plus an offset):
the pointers between variables the code makes at run time.

runtime: the snapshots NFS_ARENA_MAP writes in a race (logs/arena-*.bin, arena_map.cpp).  Every aligned
word that holds an address inside a range in use is a pointer candidate; one seen in every snapshot at the
same place is counted.  Each source and target is put to its owner -- a variable of the static map, or a
block of the heaps with who took it (EA's name, or the functions that asked, from libmain.so's symbols) --
and the report says which owner points at which.
"""
import argparse
import bisect
import collections
import os
import re
import struct
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'src', 'nfs3hp')
SECTIONS = [
    ('nfs3 DGROUP', 0x536000, 0x536000 + 226816),
    ('nfs3 BSS', 0x56e000, 0x56e000 + 4891648),
    ('eacsnd data', 0xa3b800, 0xa3b800 + 6656),
    ('eacsnd BSS', 0xa3d800, 0xa3d800 + 2560),
    ('voodoo2a data', 0xa91200, 0xa91200 + 7680),
    ('voodoo2a BSS', 0xa93200, 0xa93200 + 6656),
]
HEX = re.compile(r'\b0x([0-9a-fA-F]{6,8})\b')
NAMED = re.compile(r'\b(k[A-Z]\w*)\s*=\s*0x([0-9a-fA-F]{6,8})\b')
COMMENT = re.compile(r'//[^\n]*|/\*.*?\*/', re.S)


def section_of(address):
    for name, start, end in SECTIONS:
        if start <= address < end:
            return name
    return None


def source_files():
    for d, _, fs in os.walk(SRC):
        for f in fs:
            if f.endswith(('.cpp', '.h', '.inc')) and not f.endswith('.DGROUP.cpp'):
                yield os.path.join(d, f)


def static_map():
    """variables: sorted list of (address, names, files); uses: address -> Counter(file)."""
    names = collections.defaultdict(set)
    uses = collections.defaultdict(collections.Counter)
    for path in source_files():
        rel = os.path.relpath(path, SRC).replace(os.sep, '/')
        text = COMMENT.sub(' ', open(path, encoding='utf-8', errors='replace').read())
        for m in NAMED.finditer(text):
            a = int(m.group(2), 16)
            if section_of(a):
                names[a].add(m.group(1))
        for m in HEX.finditer(text):
            a = int(m.group(1), 16)
            if section_of(a):
                uses[a][rel] += 1
    starts = sorted(set(names) | set(uses))
    variables = []
    for a in starts:
        if a in names or not variables or section_of(a) != section_of(variables[-1][0]):
            variables.append([a, set(names.get(a, ())), collections.Counter()])
        variables[-1][2].update(uses.get(a, {}))
    return variables, uses


def write_static(out):
    variables, uses = static_map()
    by_files = collections.Counter()
    lines = ['# The static data map', '',
             'Every address of the game\'s data the port names, grouped into variables (a named constant starts one).', '']
    for sname, start, end in SECTIONS:
        vs = [v for v in variables if start <= v[0] < end]
        lines.append('## %s (0x%x..0x%x): %d variables' % (sname, start, end, len(vs)))
        lines.append('')
        lines.append('| address | names | files (uses) |')
        lines.append('|---|---|---|')
        for a, ns, files in vs:
            by_files[len(files)] += 1
            fl = ', '.join('%s %d' % (f.replace('native_', '').replace('.cpp', ''), n) for f, n in files.most_common(6))
            if len(files) > 6:
                fl += ', +%d' % (len(files) - 6)
            lines.append('| 0x%06x | %s | %s |' % (a, ' '.join(sorted(ns)[:3]), fl))
        lines.append('')
    head = ['Variables by how many files name them: ' +
            ', '.join('%d file%s: %d' % (k, '' if k == 1 else 's', by_files[k]) for k in sorted(by_files)), '']
    open(out, 'w', encoding='utf-8').write('\n'.join(lines[:3] + head + lines[3:]) + '\n')
    print('%d variables, %d addresses; %s' % (len(variables), len(uses), head[0]))


# ---- stores ----

STORE_CALL = re.compile(r'\b(setDword|put|putDword|setDwordAt|setPointer|store)\s*\(')
# The value of a store that is a data address: a constant alone, plus an offset, or either side of a choice.
ADDRESS_VALUE = re.compile(r'^\(?\s*(k[A-Z]\w*|0x[0-9a-fA-F]{6})\b\s*(\+[^()]*|\+\s*\w+\s*\*\s*\w+)?\s*\)?$')


def call_arguments(text, at):
    depth, cur, args, i = 1, at, [], at
    while i < len(text) and depth:
        c = text[i]
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        elif c == ',' and depth == 1:
            args.append(text[cur:i])
            cur = i + 1
        i += 1
    args.append(text[cur:i - 1])
    return args


def write_stores(out):
    """Every dword store (setDword, put, ...) whose value is a data address: the code that makes a pointer
    from one variable of the data to another at run time, which the relocations of nfs3.exe do not show."""
    variables, _ = static_map()
    starts = [v[0] for v in variables]

    def var_of(a):
        i = bisect.bisect_right(starts, a) - 1
        if i >= 0 and section_of(starts[i]) == section_of(a):
            v = variables[i]
            return sorted(v[1])[0] if v[1] else '0x%06x' % v[0]
        return '0x%06x' % a

    found = collections.defaultdict(list)
    for path in source_files():
        rel = os.path.relpath(path, SRC).replace(os.sep, '/')
        text = COMMENT.sub(lambda x: re.sub(r'[^\n]', ' ', x.group(0)), open(path, encoding='utf-8', errors='replace').read())
        consts = {m.group(1): int(m.group(2), 16) for m in NAMED.finditer(text) if section_of(int(m.group(2), 16))}
        for m in STORE_CALL.finditer(text):
            args = call_arguments(text, m.end())
            if len(args) < 2:
                continue
            value = ' '.join(args[-1].split())
            sides = value.split('?', 1)[1].split(':') if '?' in value else [value]
            for side in sides:
                mv = ADDRESS_VALUE.match(side.strip())
                if not mv:
                    continue
                token = mv.group(1)
                a = int(token, 16) if token.startswith('0x') else consts.get(token)
                if a is None or not section_of(a):
                    continue
                place = ' '.join(args[-2].split()) if len(args) >= 2 else ''
                found[var_of(a)].append((rel, text.count('\n', 0, m.start()) + 1, place, value))
    total = sum(len(v) for v in found.values())
    lines = ['# Stores of a data address', '',
             '%d places where the code writes the address of a variable of the data into the arena, %d variables pointed at.'
             % (total, len(found)), '', '| pointed at | places | where (place <- value) |', '|---|---|---|']
    for k, v in sorted(found.items(), key=lambda kv: (-len(kv[1]), kv[0])):
        lines.append('| %s | %d | %s |' % (k, len(v), '; '.join('%s:%d `%s` <- `%s`' % (r.replace('native_', ''), n, p[:40], val[:40])
                                                                for r, n, p, val in v[:3]) + ('' if len(v) <= 3 else '; +%d' % (len(v) - 3))))
    open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print('%d stores of a data address, %d variables pointed at -> %s' % (total, len(found), out))


# ---- runtime ----

def read_snapshot(path):
    data = open(path, 'rb').read()
    magic, version, clock, nranges, nblocks = struct.unpack_from('<5I', data, 0)
    assert magic == 0x4d41464e and version == 1, path
    at = 20
    ranges = []
    for _ in range(nranges):
        ranges.append(struct.unpack_from('<2I', data, at))
        at += 8
    memory = []
    for start, size in ranges:
        memory.append((start, data[at:at + size]))
        at += size
    blocks = []
    for _ in range(nblocks):
        start, size = struct.unpack_from('<2I', data, at)
        kind, nlen, ncalls, _ = struct.unpack_from('<4B', data, at + 8)
        at += 12
        name = data[at:at + nlen].decode('latin-1')
        at += nlen
        calls = list(struct.unpack_from('<%dI' % ncalls, data, at))
        at += 4 * ncalls
        blocks.append((start, size, chr(kind), name, calls))
    return clock, memory, blocks


def symbolizer():
    sdk = os.environ.get('ANDROID_SDK', 'D:/Android_SDK')
    ndk = os.path.join(sdk, 'ndk')
    for v in sorted(os.listdir(ndk), reverse=True):
        p = os.path.join(ndk, v, 'toolchains', 'llvm', 'prebuilt', 'windows-x86_64', 'bin', 'llvm-symbolizer.exe')
        if os.path.exists(p):
            return p
    return None


def symbolize(lib, offsets):
    tool = symbolizer()
    if not tool or not lib or not offsets:
        return {}
    offsets = sorted(offsets)
    out = subprocess.run([tool, '--obj=' + lib, '--functions=short', '--demangle', '--no-inlines'],
                         input='\n'.join('0x%x' % (o - 1) for o in offsets), capture_output=True, text=True).stdout
    names = {}
    lines = [l for l in out.split('\n')]
    i = 0
    for o in offsets:
        while i < len(lines) and not lines[i].strip():
            i += 1
        fn = lines[i].strip() if i < len(lines) else '?'
        names[o] = re.sub(r'\(.*', '', fn)
        i += 2
    return names


def runtime(paths, lib, out, target=None):
    variables, _ = static_map()
    vstarts = [v[0] for v in variables]
    snaps = [read_snapshot(p) for p in paths]
    # Who took each block: the last snapshot's (the most alive).
    clock, memory, blocks = snaps[-1]
    offsets = {c for b in blocks for c in b[4]}
    names = symbolize(lib, offsets)
    noise = ('allocate', 'malloc', 'calloc', 'realloc', 'reserve', 'MemMap', 'noted', 'callers', 'Heap',
             'grow', 'thrashMalloc', 'copyToMemory', 'operator new', 'resize')

    def who_took(calls):
        fns = [names.get(c, '?') for c in calls]
        kept = [f for f in fns if not any(n in f for n in noise)]
        return kept[0] if kept else (fns[-1] if fns else '?')

    # The innermost block an address lies in: EA's inside the heaps' inside the arena's.
    order = {'e': 0, 'h': 1, 't': 1, 'm': 2}
    layers = collections.defaultdict(list)
    for start, size, kind, name, calls in blocks:
        layers[order[kind]].append((start, start + max(size, 1), kind, name, calls))
    for k in layers:
        layers[k].sort()
    lstarts = {k: [b[0] for b in layers[k]] for k in layers}

    def owner(address):
        for k in sorted(layers):
            i = bisect.bisect_right(lstarts[k], address) - 1
            if i >= 0:
                s, e, kind, name, calls = layers[k][i]
                if s <= address < e:
                    label = {'e': 'EA', 'h': 'heap', 't': 'thrash', 'm': 'block'}[kind]
                    return '%s %s' % (label, name or who_took(calls)), address - s
        sec = section_of(address)
        if sec:
            i = bisect.bisect_right(vstarts, address) - 1
            if i >= 0 and section_of(vstarts[i]) == sec:
                v = variables[i]
                nm = sorted(v[1])[0] if v[1] else '0x%06x' % v[0]
                return '%s %s' % (sec, nm), address - v[0]
            return sec, address
        return None, 0

    # Pointer candidates per snapshot: place -> value.
    def in_use(memory):
        rs = sorted((s, s + len(b)) for s, b in memory)
        return rs, [r[0] for r in rs]

    found = []
    for clock, memory, blocks in snaps:
        rs, rstarts = in_use(memory)
        cands = {}
        for start, data in memory:
            n = len(data) // 4
            words = struct.unpack_from('<%dI' % n, data, 0)
            for i, w in enumerate(words):
                if w < 0x536000:
                    continue
                j = bisect.bisect_right(rstarts, w) - 1
                if j >= 0 and w < rs[j][1]:
                    cands[start + 4 * i] = w
        found.append(cands)
    common = set(found[0])
    for c in found[1:]:
        common &= set(c)
    edges = collections.Counter()
    examples = {}
    for place in common:
        src, soff = owner(place)
        dst, doff = owner(found[-1][place])
        if src is None or dst is None:
            continue
        edges[(src, dst)] += 1
        examples.setdefault((src, dst), (soff, doff))
    lines = ['# The runtime data map', '',
             'Snapshots: ' + ', '.join('%s (clock %d)' % (os.path.basename(p), s[0]) for p, s in zip(paths, snaps)), '',
             'Pointer words seen in every snapshot: %d; owner pairs: %d.' % (len(common), len(edges)), '']
    outs = collections.defaultdict(list)
    ins = collections.defaultdict(list)
    for (src, dst), n in edges.items():
        outs[src].append((n, dst))
        ins[dst].append((n, src))
    lines += ['## Who points at whom (by source)', '']
    for src in sorted(outs, key=lambda s: -sum(n for n, _ in outs[s])):
        lst = sorted(outs[src], reverse=True)
        lines.append('- **%s** -> ' % src + '; '.join('%s x%d (+0x%x -> +0x%x)' % (d, n, *examples[(src, d)]) for n, d in lst[:12])
                     + ('' if len(lst) <= 12 else '; +%d more' % (len(lst) - 12)))
    lines += ['', '## Pointed at (by target)', '']
    for dst in sorted(ins, key=lambda s: -sum(n for n, _ in ins[s])):
        lst = sorted(ins[dst], reverse=True)
        lines.append('- **%s** <- ' % dst + '; '.join('%s x%d' % (s, n) for n, s in lst[:12])
                     + ('' if len(lst) <= 12 else '; +%d more' % (len(lst) - 12)))
    if target:
        lo, hi = target
        lines += ['', '## Holders of an address in 0x%06x..0x%06x' % (lo, hi), '',
                  'Words seen in every snapshot whose value lies in the range: where they are, what they name.', '',
                  '| holder | place | value (offset) |', '|---|---|---|']
        held = sorted(p for p in common if lo <= found[-1][p] < hi)
        for place in held:
            src, soff = owner(place)
            lines.append('| %s | 0x%06x (+0x%x) | 0x%06x (+0x%x) |' % (src, place, soff, found[-1][place], found[-1][place] - lo))
        # One snapshot's holders too, for what holds it only for a while.
        once = sorted(p for c in found for p in c if lo <= c[p] < hi and p not in common)
        if once:
            lines += ['', 'Held in some snapshots only: ' + ', '.join('0x%06x' % p for p in sorted(set(once))[:200])]
        print('%d holders of the range' % len(held))
    lines += ['', '## Blocks alive at clock %d' % clock, '']
    sizes = collections.Counter()
    counts = collections.Counter()
    for start, size, kind, name, calls in blocks:
        key = '%s %s' % ({'e': 'EA', 'h': 'heap', 't': 'thrash', 'm': 'block'}[kind], name or who_took(calls))
        sizes[key] += size
        counts[key] += 1
    lines.append('| owner | blocks | bytes |')
    lines.append('|---|---|---|')
    for key, size in sizes.most_common():
        lines.append('| %s | %d | %d |' % (key, counts[key], size))
    open(out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print('%d pointer words, %d owner pairs -> %s' % (len(common), len(edges), out))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('mode', choices=['static', 'stores', 'runtime'])
    ap.add_argument('snapshots', nargs='*')
    ap.add_argument('--lib')
    ap.add_argument('--out')
    ap.add_argument('--target', help='lo:hi, hex: list the words that hold an address in that range (runtime)')
    a = ap.parse_args()
    if a.mode == 'static':
        write_static(a.out or 'arena_static.md')
    elif a.mode == 'stores':
        write_stores(a.out or 'arena_stores.md')
    else:
        target = tuple(int(x, 16) for x in a.target.split(':')) if a.target else None
        runtime(a.snapshots, a.lib, a.out or 'arena_runtime.md', target)


if __name__ == '__main__':
    main()
