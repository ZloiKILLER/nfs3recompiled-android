#!/usr/bin/env python3
"""The leaves of the game's data: variables that can leave the arena as plain C++ objects.

  python tools/data_leaves.py [--exe D:/nfs3android/nfs-recompiled/APK/gamedata-original-cd/nfs3.exe] [--out data_leaves.md]

A variable of tools/arena_map.py's static map is a leaf when
  - nothing points at it: no relocated word of nfs3.exe's data holds an address in it, and no store of
    the code writes one (arena_map.py stores);
  - every use the sources make of it reads or writes a value at it: its address (a named constant, a
    literal, a Var/Table/Records of port.h) is the address argument of an accessor (arena.dword, put,
    at, f32, getMemory ...), never handed to another function, stored, compared or kept in a local.
Such a variable moves out by declaring it in C++ and writing its accesses as the object's: nothing
else holds its address.  The heuristic reads the sources' text; a use it cannot place counts against
the variable (the report says which), so a leaf here is a candidate, the compiler and test2 the proof.
What only the running game makes (a pointer to it in the heap) needs the runtime map.
"""
import argparse
import bisect
import collections
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import arena_map  # noqa: E402

SRC = arena_map.SRC
SECTIONS = arena_map.SECTIONS
DEFINED = re.compile(r'\b(k[A-Z]\w*)\s*(?:=|\{)\s*0x([0-9a-fA-F]{6,8})\b')
TOKEN = re.compile(r'\b(k[A-Z]\w*|0x[0-9a-fA-F]{6,8})\b')
ACCESSORS = {
    'dword', 'setDword', 'byte', 'setByte', 'word', 'setWord', 'floatAt', 'setFloat', 'at', 'put', 'putByte',
    'putWord', 'putFloat', 'putHalf', 'putDword', 'half', 'setHalf', 'load', 'store', 'wordAt', 'dwordAt',
    'f32', 'f64', 'doubleAt', 'floatFrom', 'floatOf', 'doubleOf', 'integerFrom', 'signedWord', 'signedDword',
    'upperWord', 's32At', 'loadDouble', 'loadFloat', 'fld', 'fild32', 'setWordTo', 'setDwordAt', 'getMemory',
    'record', 'item', 'storeFloat', 'setBits', 'putBits', 'byteAt', 'wordField', 'putWord16', 'storeDouble',
    'setDouble', 'putDouble', 'loadWord', 'loadByte', 'storeWord', 'storeByte', 'u32At', 'floatBitsAt',
    'settingsAt', 'placeAt',
}
WRITERS = {'setDword', 'setByte', 'setWord', 'setFloat', 'put', 'putByte', 'putWord', 'putFloat', 'putHalf',
           'putDword', 'setHalf', 'store', 'setWordTo', 'setDwordAt', 'storeFloat', 'setBits', 'putBits',
           'putWord16', 'storeDouble', 'setDouble', 'putDouble', 'storeWord', 'storeByte'}
MAY_WRITE = {'getMemory', 'record', 'item', 'Var', 'settingsAt', 'placeAt'}
WRITE_WIDTH = {'setByte': 1, 'putByte': 1, 'storeByte': 1, 'setWord': 2, 'putWord16': 2, 'storeWord': 2,
               'setHalf': 2, 'putHalf': 2, 'setDword': 4, 'putDword': 4, 'setDwordAt': 4, 'setFloat': 4,
               'putFloat': 4, 'storeFloat': 4, 'storeDouble': 8, 'setDouble': 8, 'putDouble': 8}
TYPE_WIDTH = {'u8': 1, 's8': 1, 'uint8_t': 1, 'int8_t': 1, 'char': 1, 'u16': 2, 's16': 2, 'uint16_t': 2,
              'int16_t': 2, 'u32': 4, 's32': 4, 'uint32_t': 4, 'int32_t': 4, 'float': 4, 'double': 8}
CASTS = {'u32', 's32', 'u16', 's16', 'u8', 's8', 'int32_t', 'uint32_t', 'int16_t', 'uint16_t', 'uint8_t',
         'int8_t', 'unsigned', 'int', 'static_cast', 'reinterpret_cast', 'std::uint32_t', 'std::int32_t',
         'nfs::u32', 'nfs::s32', 'std::uint8_t', 'std::uint16_t', 'std::int16_t'}
CONTEXT = re.compile(r'^\s*(app|arena|g|m|a|arena\.app\(\)|arena_|app_|m_app|this|\*this|place)\s*$')
NAME_BEFORE = re.compile(r'([A-Za-z_][\w:]*(?:\s*(?:\.|->)\s*[A-Za-z_]\w*)*)\s*(?:<[^<>()]*>)?\s*$')


def section_of(a):
    return arena_map.section_of(a)


def blank_comments(text):
    return arena_map.COMMENT.sub(lambda x: re.sub(r'[^\n]', ' ', x.group(0)), text)


def opening_paren(text, pos):
    """The '(' whose argument list holds pos, or -1 at a statement's level."""
    depth = 0
    i = pos - 1
    while i >= 0:
        c = text[i]
        if c in ')]':
            depth += 1
        elif c in '([':
            if depth == 0:
                return i if c == '(' else -1
            depth -= 1
        elif c in ';{}' and depth == 0:
            return -1
        i -= 1
    return -1


def argument_index(text, open_at, pos):
    depth = 0
    index = 0
    start = open_at + 1
    i = open_at + 1
    while i < pos:
        c = text[i]
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
        elif c == ',' and depth == 0:
            index += 1
            start = i + 1
        i += 1
    # The argument's whole text.
    end = pos
    depth = 0
    while end < len(text):
        c = text[end]
        if c in '([{':
            depth += 1
        elif c in ')]}':
            if depth == 0:
                break
            depth -= 1
        elif c == ',' and depth == 0:
            break
        end += 1
    return index, text[start:end], text[open_at + 1:start]


def classify(text, pos, end):
    """('access' | 'flow' | 'value', detail) for the token text[pos:end]."""
    after = text[end:end + 12]
    if re.match(r'\s*\(', after) or re.match(r'\s*\.set\b', after):
        return 'access', 'Var'
    if re.match(r'\s*(=|\{)\s*0x', after):
        return 'definition', ''
    if re.search(r'\bk[A-Z]\w*\s*(=|\{)\s*$', text[max(0, pos - 80):pos]):
        # A constant named for it (kName = 0x...), or another named from it (kNext = kName + 4).
        return 'definition', ''
    at = pos
    while True:
        open_at = opening_paren(text, at)
        if open_at < 0:
            return 'flow', 'statement'
        m = NAME_BEFORE.search(text[max(0, open_at - 80):open_at])
        name = m.group(1).replace(' ', '') if m else ''
        base = re.split(r'\.|->|::', name)[-1] if name else ''
        if base in CASTS or name in CASTS or (not name and text[open_at - 1:open_at] in ('(', ' ', '!', '-', '+', '*')):
            at = open_at  # a cast or a bracket: the use is the enclosing call's
            continue
        if base in ('if', 'while', 'switch', 'for', 'return', 'sizeof'):
            return 'flow', base
        if base in ACCESSORS:
            index, argument, before = argument_index(text, open_at, pos)
            # The address argument: the first that is not the app or the arena.
            leading = [x for x in before.split(',') if x.strip()]
            first = 0
            for x in leading:
                if CONTEXT.match(x):
                    first += 1
                else:
                    break
            if index == first:
                return 'access', base
            return 'value', base
        return 'value', base or '?'


def main(argv=None, collect=None):
    """Writes the report; with collect (a dict), fills it with the analysis instead (for tools built on it)."""
    ap = argparse.ArgumentParser()
    ap.add_argument('--exe', default='D:/nfs3android/nfs-recompiled/APK/gamedata-original-cd/nfs3.exe')
    ap.add_argument('--out', default='data_leaves.md')
    a = ap.parse_args(argv)
    variables, _ = arena_map.static_map()
    starts = [v[0] for v in variables]
    names = {}
    for v in variables:
        names[v[0]] = sorted(v[1])[0] if v[1] else '0x%06x' % v[0]

    def var_of(address):
        i = bisect.bisect_right(starts, address) - 1
        if i >= 0 and section_of(starts[i]) == section_of(address):
            return starts[i]
        return None

    # Global names (headers' constants serve many files).
    files = {}
    global_names = collections.defaultdict(set)
    for path in arena_map.source_files():
        rel = os.path.relpath(path, SRC).replace(os.sep, '/')
        text = blank_comments(open(path, encoding='utf-8', errors='replace').read())
        files[rel] = text
        for m in DEFINED.finditer(text):
            ad = int(m.group(2), 16)
            if section_of(ad):
                global_names[m.group(1)].add(ad)
    uses = collections.defaultdict(collections.Counter)  # var -> Counter((kind, detail))
    used_in = collections.defaultdict(collections.Counter)  # var -> Counter(file)
    examples = collections.defaultdict(list)
    sites = collections.defaultdict(list)  # var -> [(file, start, end, kind, detail, token)]
    for rel, text in files.items():
        local = {}
        for m in DEFINED.finditer(text):
            ad = int(m.group(2), 16)
            if section_of(ad):
                local[m.group(1)] = ad
        for m in TOKEN.finditer(text):
            tok = m.group(1)
            if tok.startswith('0x'):
                ad = int(tok, 16)
            elif tok in local:
                ad = local[tok]
            elif len(global_names.get(tok, ())) == 1:
                ad = next(iter(global_names[tok]))
            else:
                continue
            if not section_of(ad):
                continue
            v = var_of(ad)
            if v is None:
                continue
            kind, detail = classify(text, m.start(), m.end())
            if kind == 'definition':
                continue
            uses[v][(kind, detail)] += 1
            sites[v].append((rel, m.start(), m.end(), kind, detail, tok, ad))
            used_in[v][rel] += 1
            if kind != 'access' and len(examples[v]) < 3:
                examples[v].append('%s:%d %s' % (rel.replace('native_', ''), text.count('\n', 0, m.start()) + 1, detail))
    # Pointed at: nfs3.exe's relocations and the code's stores.
    pointed = collections.Counter()
    try:
        import pefile
        pe = pefile.PE(a.exe)
        base = pe.OPTIONAL_HEADER.ImageBase
        image = pe.get_memory_mapped_image()
        for block in pe.DIRECTORY_ENTRY_BASERELOC:
            for e in block.entries:
                if e.type != 3:
                    continue
                r = e.rva + base
                if not (0x536000 <= r < 0x536000 + 226816):
                    continue
                value = struct.unpack_from('<I', image, r - base)[0]
                if section_of(value):
                    v = var_of(value)
                    if v is not None:
                        pointed[v] += 1
    except Exception as error:  # noqa: BLE001
        print('relocations not read: %s' % error)
    store = re.compile(r'\b(setDword|put|putDword|setDwordAt|setPointer|store)\s*\(')
    for rel, text in files.items():
        local = {m.group(1): int(m.group(2), 16) for m in DEFINED.finditer(text) if section_of(int(m.group(2), 16))}
        for m in store.finditer(text):
            args = arena_map.call_arguments(text, m.end())
            if len(args) < 2:
                continue
            value = ' '.join(args[-1].split())
            for side in (value.split('?', 1)[1].split(':') if '?' in value else [value]):
                mv = arena_map.ADDRESS_VALUE.match(side.strip())
                if not mv:
                    continue
                t = mv.group(1)
                ad = int(t, 16) if t.startswith('0x') else local.get(t, next(iter(global_names[t])) if len(global_names.get(t, ())) == 1 else None)
                if ad is not None and section_of(ad):
                    v = var_of(ad)
                    if v is not None:
                        pointed[v] += 1

    def extent(v):
        i = starts.index(v)
        sec = [s for s in SECTIONS if s[1] <= v < s[2]][0]
        nxt = starts[i + 1] if i + 1 < len(starts) and starts[i + 1] < sec[2] else sec[2]
        return nxt - v

    # Records: a clear, fill or copy with a constant start and length that runs past the variable it starts
    # in covers its neighbours too -- one record the names split; it moves whole, and what it covers is written.
    record_of = {v: v for v in starts}

    def head(v):
        while record_of[v] != v:
            v = record_of[v]
        return v

    covered_written = set()
    bulk = re.compile(r'\b(clearBytes|fillBytes|memset|memmove|memcpy|moveMemory|copyBytes|copyDwords|copyString|fillPattern)\s*\(')
    for rel, text in files.items():
        local = {m.group(1): int(m.group(2), 16) for m in DEFINED.finditer(text)}
        sizes = {m.group(1): int(m.group(2).rstrip('u'), 0)
                 for m in re.finditer(r'\b(k[A-Z]\w*)\s*=\s*(0x[0-9a-fA-F]+u?|\d+u?)\s*[;,]', text)}
        for m in bulk.finditer(text):
            args = [x.strip() for x in arena_map.call_arguments(text, m.end())]
            args = [x for x in args if not CONTEXT.match(x)]
            fn = m.group(1)
            if len(args) < 2:
                continue
            if fn == 'clearBytes':
                spans = [(args[0], args[1], True)]
            elif fn in ('memset', 'fillBytes', 'fillPattern'):
                spans = [(args[0], args[-1], True)]
            elif len(args) >= 3:
                scale = '*4' if fn == 'copyDwords' else ''
                spans = [(args[0], args[2] + scale, True), (args[1], args[2] + scale, False)]
            else:
                continue
            for at, count, writes in spans:
                times = 4 if count.endswith('*4') else 1
                count = count[:-2] if times == 4 else count
                start = int(at, 16) if re.match(r'^0x[0-9a-fA-F]{6,8}$', at) else local.get(at)
                if start is None or not section_of(start):
                    continue
                if re.match(r'^(0x[0-9a-fA-F]+|\d+)u?$', count):
                    length = int(count.rstrip('u'), 0) * times
                elif count in sizes:
                    length = sizes[count] * times
                else:
                    continue
                first = var_of(start)
                if first is None:
                    continue
                i = starts.index(first)
                while i + 1 < len(starts) and starts[i + 1] < start + length and section_of(starts[i + 1]) == section_of(start):
                    i += 1
                    record_of[head(starts[i])] = head(first)
                    if writes:
                        covered_written.add(starts[i])
    members = collections.defaultdict(list)
    for v in starts:
        members[head(v)].append(v)

    leaves, handed, only_flows = [], [], []
    for v in starts:
        c = uses.get(v)
        if not c:
            continue
        other = {k: n for k, n in c.items() if k[0] != 'access'}
        group = members[head(v)]
        if len(group) > 1 and any(pointed[w] or any(k[0] != 'access' for k in uses.get(w, {})) for w in group):
            handed.append(v)  # a record with a member pointed at or handed on
            continue
        if pointed[v]:
            handed.append(v)
        elif not other:
            leaves.append(v)
        elif all(k[0] == 'flow' for k in other):
            only_flows.append(v)
        else:
            handed.append(v)
    reasons = collections.Counter()
    for v in handed + only_flows:
        for (kind, detail), n in uses[v].items():
            if kind != 'access':
                reasons['%s %s' % (kind, detail)] += n
    by_section = collections.Counter(section_of(v) for v in leaves)
    lines = ['# The leaves of the data', '',
             'Variables used: %d.  Leaves (every use an access, nothing pointing at them): **%d** (%d bytes up to '
             'the next variable).  Leaves but for uses kept in a local or compared (`flow`): %d.  Pointed at or '
             'handed on: %d (%d of them pointed at).' % (
                 len(uses), len(leaves), sum(extent(v) for v in leaves), len(only_flows), len(handed),
                 sum(1 for v in handed if pointed[v])), '',
             'Leaves by section: ' + ', '.join('%s %d' % kv for kv in by_section.most_common()), '',
             '## What keeps the rest from being leaves (uses)', '', '| use | count |', '|---|---|']
    for k, n in reasons.most_common(40):
        lines.append('| %s | %d |' % (k, n))
    # Read only: no use writes (a writer, or a reference that may write: getMemory, record, item, Var).
    # A write is as wide as its accessor: a dword stored at a variable's address also writes the variables
    # named inside its four bytes (0x55d26c's colour dword covers the fog bytes at 0x55d26d and 0x55d26e).
    # A write at an index, not a constant, may reach past the variable's end: `indexed` keeps where.
    overlap_written = set()
    indexed = []
    for w, ss in sites.items():
        for rel, start, end, kind, detail, tok, ad in ss:
            if kind != 'access' or not (detail in WRITERS or detail in MAY_WRITE):
                continue
            text = files[rel]
            open_at = opening_paren(text, start)
            if open_at < 0:
                width = 8  # Var(...).set
            elif detail in WRITE_WIDTH:
                width = WRITE_WIDTH[detail]
            else:
                tm = re.search(r'<\s*([\w:]+)\s*>\s*$', text[max(0, open_at - 40):open_at])
                width = TYPE_WIDTH.get(tm.group(1).split('::')[-1], 8) if tm else 8
            at = ad
            if open_at >= 0:
                _, argument, _ = argument_index(text, open_at, start)
                argument = ' '.join(argument.split())
                om = re.fullmatch(re.escape(tok) + r'\s*\+\s*(0x[0-9a-fA-F]+|\d+)u?', argument)
                if om:
                    at = ad + int(om.group(1), 0)
                elif argument != tok:
                    indexed.append((w, rel, text.count('\n', 0, start) + 1))
                    continue
            i = bisect.bisect_right(starts, at) - 1
            while 0 <= i < len(starts) and starts[i] < at + width:
                if section_of(starts[i]) == section_of(at):
                    overlap_written.add(starts[i])
                i += 1

    def written(v):
        return v in covered_written or v in overlap_written or any(
            k[0] == 'access' and (k[1] in WRITERS or k[1] in MAY_WRITE) for w in members[head(v)] for k in uses.get(w, {}))

    read_only = [v for v in leaves if not written(v)]
    one_file = [v for v in leaves if len(used_in[v]) == 1]
    if collect is not None:
        collect.update(locals())
        return
    lines += ['', '## Leaves read only and written', '',
              'Read only (every use a read; the value is the image\'s, a constant): %d, %d of them in DGROUP '
              '(%d bytes).  Written: %d (%d bytes).  Named by one file only: %d.' % (
                  len(read_only), sum(1 for v in read_only if section_of(v) == 'nfs3 DGROUP'),
                  sum(extent(v) for v in read_only), len(leaves) - len(read_only),
                  sum(extent(v) for v in leaves if written(v)), len(one_file)), '']
    per_file = collections.Counter()
    for v in leaves:
        for f in used_in[v]:
            per_file[f] += 1
    lines += ['Leaves by the file naming them (a leaf named by several counts in each): ' +
              ', '.join('%s %d' % (f.replace('native_', '').replace('.cpp', ''), n) for f, n in per_file.most_common(40)), '']
    lines += ['## Leaves', '', '| variable | address | bytes | uses | read only | files |', '|---|---|---|---|---|---|']
    for v in leaves:
        lines.append('| %s | 0x%06x | %d | %d | %s | %s |' % (
            names[v], v, extent(v), sum(uses[v].values()), 'no' if written(v) else 'yes',
            ', '.join(f.replace('native_', '').replace('.cpp', '') for f in sorted(used_in[v]))))
    lines += ['', '## Leaves but for flows', '', '| variable | address | examples |', '|---|---|---|']
    for v in only_flows:
        lines.append('| %s | 0x%06x | %s |' % (names[v], v, '; '.join(examples[v])))
    open(a.out, 'w', encoding='utf-8').write('\n'.join(lines) + '\n')
    print(lines[2])
    print(lines[4])
    print('-> %s' % a.out)


if __name__ == '__main__':
    main()
