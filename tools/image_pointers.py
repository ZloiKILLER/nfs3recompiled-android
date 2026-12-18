#!/usr/bin/env python3
"""The pointers in the game's initialised data, from nfs3.exe's relocations.

  python tools/image_pointers.py [--exe D:/nfs3android/nfs-recompiled/APK/gamedata-original-cd/nfs3.exe] [--out report.md]

Every word of nfs3.exe's data (DGROUP, 0x536000..) that the loader relocates holds an address: of code (a
function the data names -- a handler, a callback; the port keeps these as identifiers) or of data (a table
of strings, a record pointing at another).  The exe is checked against the port's image
(src/nfs3hp/disassembly/nfs3hp.DGROUP.cpp) before anything is read from it.  Each pointer is put to the
variables of tools/arena_map.py's static map, at both ends, and the report lists which variable points at
which, and the data words the port's image no longer matches (written over by the port).
"""
import argparse
import collections
import os
import re
import struct
import sys

import pefile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import arena_map  # noqa: E402

ROOT = arena_map.ROOT
DGROUP = 0x536000
CODE = (0x401000, 0x534000)


def port_image():
    text = open(os.path.join(ROOT, 'src', 'nfs3hp', 'disassembly', 'nfs3hp.DGROUP.cpp'), encoding='utf-8').read()
    body = text[text.index('{', text.index('s_DGROUPSegment')) + 1:text.index('};')]
    return bytes(int(x, 16) for x in re.findall(r'0x([0-9a-fA-F]{2})', body))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', default='D:/nfs3android/nfs-recompiled/APK/gamedata-original-cd/nfs3.exe')
    ap.add_argument('--out', default='image_pointers.md')
    a = ap.parse_args()
    pe = pefile.PE(a.exe)
    base = pe.OPTIONAL_HEADER.ImageBase
    image = pe.get_memory_mapped_image()
    ours = port_image()
    theirs = image[DGROUP - base:DGROUP - base + len(ours)]
    differ = sum(1 for x, y in zip(ours, theirs) if x != y)
    print('exe %s: base 0x%x; DGROUP %d bytes, %d differ from the port\'s image' % (a.exe, base, len(ours), differ))
    relocs = []
    for block in pe.DIRECTORY_ENTRY_BASERELOC:
        for e in block.entries:
            if e.type == 3:  # HIGHLOW
                relocs.append(e.rva + base)
    data = [r for r in relocs if DGROUP <= r < DGROUP + len(ours)]
    variables, _ = arena_map.static_map()
    starts = [v[0] for v in variables]

    def var(address):
        import bisect
        i = bisect.bisect_right(starts, address) - 1
        if i >= 0 and arena_map.section_of(starts[i]) == arena_map.section_of(address):
            v = variables[i]
            return (sorted(v[1])[0] if v[1] else '0x%06x' % v[0]), address - v[0]
        sec = arena_map.section_of(address)
        return (sec or '?'), 0

    to_code = collections.Counter()
    edges = collections.Counter()
    example = {}
    changed = 0
    for r in data:
        value = struct.unpack_from('<I', ours, r - DGROUP)[0]
        original = struct.unpack_from('<I', theirs, r - DGROUP)[0]
        if value != original:
            changed += 1
        src, soff = var(r)
        if CODE[0] <= original < CODE[1]:
            to_code[src] += 1
            continue
        dst, doff = var(original)
        edges[(src, dst)] += 1
        example.setdefault((src, dst), (r, original))
    lines = ['# Pointers in the initialised data (nfs3.exe relocations)', '',
             '%d relocated words in DGROUP: %d to code (function identities), %d to data; '
             '%d of them the port\'s image holds differently.' % (len(data), sum(to_code.values()),
                                                                 sum(edges.values()), changed), '',
             '## Data -> data', '', '| variable | points at | words | first (place -> value) |', '|---|---|---|---|']
    for (src, dst), n in sorted(edges.items(), key=lambda kv: (-kv[1], kv[0])):
        r, v = example[(src, dst)]
        lines.append('| %s | %s | %d | 0x%06x -> 0x%06x |' % (src, dst, n, r, v))
    lines += ['', '## Data -> code (function identities)', '', '| variable | words |', '|---|---|']
    for src, n in to_code.most_common():
        lines.append('| %s | %d |' % (src, n))
    open(a.out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print('%d to code, %d data->data words in %d pairs -> %s' % (sum(to_code.values()), sum(edges.values()), len(edges), a.out))


if __name__ == '__main__':
    main()
