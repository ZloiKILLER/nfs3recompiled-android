"""Frames on the game's stack: for each function with one, where the frame's addresses go.

python tools/stack/frames.py src/nfs3hp [--list]
  -> diagnostics/stack/frames.json and a summary: frames no address is taken of (they keep
     the layout only), frames only read and written, frames handed to callees (and to which).
"""
import re, glob, sys, collections, os, json


FRAME_DECL = re.compile(r'\b(?:const\s+)?(?:fe::)?(GuestFrame|Frame)\s+(\w+)\s*[({]')
WORD = re.compile(r'[A-Za-z_]\w*')

# Callees that only read or write the arena at an address: the address can be a host pointer then.
ACCESS = {
    'store', 'storeFloat', 'loadFloat', 'put', 'at', 'dword', 'setDword', 'byte', 'setByte', 'word', 'setWord',
    'floatAt', 'setFloat', 'half', 'integerAt', 'doubleAt', 'copyDwords', 'getMemory', 'u8At', 'u16At', 'u32At',
    'f32At', 'putFloat', 'putWord', 'putByte', 'putHalf', 'readFloat', 'writeFloat', 'read32', 'write32', 'memcpy',
    'memset', 'floatConstant', 'setU32', 'setU16', 'setU8', 'u32Of', 'floatOf', 'setFloatAt', 'fld', 'fstp',
    # more of the files' own arena readers, writers and copiers
    'f32', 'f64', 'floatFrom', 'floatIn', 's32At', 'f32At', 'putHalf', 'putByte', 'putWord', 'sdword', 'sword',
    'sbyte', 'copy3', 'copyWords', 'copyBytes', 'moveMemory', 'moveForward', 'loadDouble', 'storeDouble',
    'doubleOf', 'fldAt', 'set32', 'get32', 'set16', 'set8', 'word16', 'integerFrom', 'floatBitsAt',
}
VEC = {'offsetVectorList', 'scaleVectorsBy', 'scaleVectorList', 'dotProduct', 'multiplyMatrix', 'transformPointList',
       'makeUnitVector', 'vectorLength', 'normaliseVector', 'dotOf', 'offsetVectorsEax', 'scaleVectorsEax',
       'multiplyMatrixEax'}


def functions(text):
    lines = text.split('\n')
    i = 0
    out = []
    while i < len(lines):
        if lines[i].rstrip() == '{' and i > 0:
            prev = lines[i - 1]
            head = prev.lstrip()
            if head.startswith('namespace') or head.startswith('struct') or head.startswith('class') or head.startswith('enum') \
                    or prev.rstrip().endswith('=') or head.startswith('extern'):
                i += 1
                continue
            # header: back to a blank line or a comment end
            j = i - 1
            while j > 0 and lines[j - 1].strip() and not lines[j - 1].strip().endswith('*/') and not lines[j - 1].startswith('//') \
                    and not lines[j - 1].rstrip().endswith(';') and not lines[j - 1].rstrip().endswith('}'):
                j -= 1
            k = i + 1
            while k < len(lines) and not lines[k].startswith('}'):
                k += 1
            out.append((j, i, k, '\n'.join(lines[j:i]).strip(), '\n'.join(lines[i:k + 1])))
            i = k + 1
            continue
        i += 1
    return out


def callee_at(body, pos):
    """The callee of the innermost call around pos, or None."""
    depth = 0
    p = pos - 1
    while p >= 0:
        c = body[p]
        if c in ')]':
            depth += 1
        elif c in '([':
            if depth == 0:
                if c == '[':
                    return '[]'
                # text before '('
                q = p - 1
                while q >= 0 and body[q] == ' ':
                    q -= 1
                end = q + 1
                # template args
                if q >= 0 and body[q] == '>':
                    d = 0
                    while q >= 0:
                        if body[q] == '>':
                            d += 1
                        elif body[q] == '<':
                            d -= 1
                            if d == 0:
                                q -= 1
                                break
                        q -= 1
                while q >= 0 and (body[q].isalnum() or body[q] in '_:.>-'):
                    if body[q] == '>' and (q == 0 or body[q - 1] != '-'):
                        break
                    q -= 1
                return body[q + 1:end].strip() or '(expr)'
            depth -= 1
        elif c in ';{}' and depth == 0:
            return None
        p -= 1
    return None


def core_of(callee):
    m = re.match(r'(?:fe::|guest::)?direct\s*<\s*[^,]+,\s*([\w:]+)', callee)
    if m:
        return m.group(1).split('::')[-1]
    m = re.match(r'(?:fe::)?feCore\s*<\s*[^,]+,\s*([\w:]+)', callee)
    if m:
        return m.group(1).split('::')[-1]
    name = re.sub(r'<.*', '', callee)
    return name.split('::')[-1].split('.')[-1].split('->')[-1]


OUT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'diagnostics', 'stack')


def main(root, LIST):
    stats = collections.Counter()
    esc = collections.Counter()
    per_file = collections.Counter()
    convertible = []
    unused = []
    records = []
    for path in sorted(glob.glob(os.path.join(root, '*.cpp'))):
        text = open(path, encoding='utf-8', errors='replace').read().replace('\r\n', '\n')
        fname = os.path.basename(path)
        for (j, i, k, head, body) in functions(text):
            decls = list(FRAME_DECL.finditer(body))
            if not decls:
                continue
            names = set()
            for d in decls:
                if d.group(1) == 'GuestFrame':
                    names.add(d.group(2))
            uses_frame_call = re.search(r'\b\w+\.frame\(\)', body) is not None
            # derived names: `name = expr` at a statement's top level, declarations' commas split
            def split_top(stmt):
                parts, depth, cur = [], 0, ''
                for ch in stmt:
                    if ch in '([{<':
                        depth += 1
                    elif ch in ')]}>':
                        depth -= 1
                    if ch == ',' and depth == 0:
                        parts.append(cur); cur = ''
                    else:
                        cur += ch
                parts.append(cur)
                return parts
            assigns = []
            for stmt in re.split(r'[;{}]', body):
                for part in split_top(stmt):
                    m = re.match(r'\s*(?:const\s+)?(?:nfs::)?(?:u32|auto|std::uint32_t|i32|std::int32_t)?\s*([A-Za-z_]\w*)\s*=\s*(.*)$', part, re.S)
                    if m and not m.group(2).startswith('='):
                        assigns.append((m.group(1), m.group(2)))
            changed = True
            while changed:
                changed = False
                for lhs, rhs in assigns:
                    if lhs in names:
                        continue
                    top = rhs
                    if not re.search(r'\.frame\(\)', top) or True:
                        # a value read through a call is not an address: calls' arguments dropped
                        prev = None
                        while prev != top:
                            prev = top
                            top = re.sub(r'(?<![\w.])(?!frame)([A-Za-z_][\w:.>-]*)\s*(<[^<>()]*>)?\s*\((?![^()]*\.frame\(\)\s*$)[^()]*\)', '0', top)
                    toks = set(WORD.findall(top))
                    if (toks & names) or re.search(r'\.frame\(\)', top) or re.search(r'\.frame\(\)', rhs) and re.match(r'\s*\w+\.frame\(\)', rhs):
                        names.add(lhs)
                        changed = True
            escapes = collections.Counter()
            vec = 0
            acc = 0
            total = 0
            pats = [re.compile(r'\b%s\b' % re.escape(n)) for n in names] + [re.compile(r'\b\w+\.frame\(\)')]
            for pat in pats:
                for m in pat.finditer(body):
                    s = m.start()
                    # skip the declaration itself and derivation lhs
                    after = body[m.end():m.end() + 3]
                    if re.match(r'\s*=[^=]', body[m.end():m.end() + 3]):
                        continue
                    line_start = body.rfind('\n', 0, s) + 1
                    line = body[line_start:body.find('\n', s)]
                    if FRAME_DECL.search(line) and m.group(0) in [d.group(2) for d in decls]:
                        continue
                    total += 1
                    callee = callee_at(body, s)
                    if callee is None:
                        # derivation rhs or a plain expression
                        stmt_start = max(body.rfind(';', 0, s), body.rfind('{', 0, s), body.rfind('}', 0, s))
                        stmt = body[stmt_start + 1:s]
                        if re.search(r'\breturn\b', stmt):
                            escapes['(return)'] += 1
                        continue
                    core = core_of(callee)
                    if core in VEC:
                        vec += 1
                    elif core in ACCESS:
                        acc += 1
                    elif core in ('[]',):
                        escapes['[lambda]'] += 1
                    else:
                        escapes[core] += 1
            rec = dict(file=fname, line=i + 1, head=head.split('\n')[-1][:100], frames=len(decls), names=len(names),
                       uses=total, vec=vec, acc=acc, escapes=dict(escapes))
            records.append(rec)
            stats['functions'] += 1
            per_file[fname] += 1
            if total == 0:
                unused.append(rec)
            elif not escapes:
                convertible.append(rec)
            for e, n in escapes.items():
                esc[e] += 1

    print('functions with frames:', stats['functions'])
    print('frame unused (no address taken):', len(unused))
    print('frame only read/written and vector math:', len(convertible),
          ' of them with vector math:', sum(1 for r in convertible if r['vec']))
    print('top escaping callees (functions that hand a frame address to it):')
    for e, n in esc.most_common(60):
        print('  %4d %s' % (n, e))
    os.makedirs(OUT, exist_ok=True)
    json.dump(records, open(os.path.join(OUT, 'frames.json'), 'w'), indent=1)
    if LIST:
        for r in convertible:
            print(r['file'], r['line'], r['head'], 'vec=%d acc=%d' % (r['vec'], r['acc']))


if __name__ == '__main__':
    main(sys.argv[1], '--list' in sys.argv)
