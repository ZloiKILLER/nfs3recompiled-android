"""Reads of a game-stack frame before the function wrote there: what the stack's leftovers feed.

python tools/stack/stale.py src/nfs3hp [file...]   -> diagnostics/stack/stale.json and a summary.

For each function with a frame (fe::Frame, GuestFrame, Frame) the frame's addresses are followed
in the text's order: the arena accessors read or write them (sizes known), the vector helpers read
their inputs and write their outputs, any other callee handed one is taken to write everything
from there up (it may be an out-parameter; that it might read it first is reported apart, as
'handed first').  A read of bytes nothing wrote before is 'read first'.
"""
import re, glob, sys, os, json, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import frames as fl

root = sys.argv[1]
only = set(sys.argv[2:])

ACC_READ = {'at': 4, 'loadFloat': 4, 'f32': 4, 'f64': 8, 'integerAt': 4, 'doubleAt': 8, 'floatFrom': 4, 'floatIn': 4,
            'fld': 4, 'half': 2, 'byte': 1, 'dword': 4, 'floatAt': 4, 'word': 2, 'loadDouble': 8, 'sdword': 4,
            'floatConstant': 4, 'u32At': 4, 'f32At': 4, 'readFloat': 4, 'fldAt': 4, 'signedByte': 1, 'sbyte': 1,
            'shalf': 2, 'qword': 8, 'floatOf': 4, 'fild': 4}
ACC_WRITE = {'put': 4, 'putFloat': 4, 'putHalf': 2, 'putByte': 1, 'store': 4, 'storeFloat': 4, 'setDword': 4,
             'setFloat': 4, 'setWord': 2, 'setByte': 1, 'putWord': 2, 'storeDouble': 8, 'putDouble': 8, 'fstp': 4,
             'setU32': 4, 'writeFloat': 4}
# vector helpers: argument roles after (app, ts) / the core's own args, with sizes
VEC = {
    'offsetVectorList': ['n', 'R12', 'R12', 'W12'], 'offsetVectorsEax': ['n', 'R12', 'R12', 'W12'],
    'scaleVectorsBy': ['n', 'R12', 'v', 'W12'], 'scaleVectorList': ['n', 'R12', 'v', 'W12'],
    'scaleVectorsEax': ['n', 'R12', 'v', 'W12'],
    'dotProduct': ['R12', 'R12'], 'dotOf': ['R12', 'R12'], 'dot': ['R12', 'R12'],
    'multiplyMatrix': ['R36', 'R36', 'W36'], 'multiplyMatrixEax': ['R36', 'R36', 'W36'],
    'transformPointList': ['n', 'R12', 'R36', 'R12', 'W12'],
    'makeUnitVector': ['R12', 'W12'], 'vectorLength': ['R12'], 'length': ['R12'], 'normaliseVector': ['R12'],
    'transpose': ['R36', 'W36'], 'subtractVectors': ['R12', 'R12', 'W12'], 'addVectors': ['R12', 'R12', 'W12'],
    'scaleVector': ['R12', 'v', 'W12'], 'copy3': ['R12', 'W12'],
}


def split_args(body, open_pos):
    """The arguments' (start, end) of the call whose '(' is at open_pos."""
    depth = 0
    args = []
    start = open_pos + 1
    p = open_pos
    while p < len(body):
        c = body[p]
        if c in '([{':
            depth += 1
        elif c in ')]}':
            depth -= 1
            if depth == 0:
                args.append((start, p))
                return args, p
        elif c == ',' and depth == 1:
            args.append((start, p))
            start = p + 1
        p += 1
    return args, p


def enclosing_call(body, pos):
    """(callee text, '(' position) of the innermost call around pos."""
    depth = 0
    p = pos - 1
    while p >= 0:
        c = body[p]
        if c in ')]':
            depth += 1
        elif c in '([':
            if depth == 0:
                if c == '[':
                    return None, None
                callee = fl.callee_at(body, p + 1)
                return callee, p
            depth -= 1
        elif c in ';{}' and depth == 0:
            return None, None
        p -= 1
    return None, None


NUM = re.compile(r'^(0x[0-9a-fA-F]+|\d+)u?$')


def evaluate(expr, consts):
    expr = expr.strip()
    toks = re.findall(r'0x[0-9a-fA-F]+u?|\d+u?|[A-Za-z_]\w*|[-+*()]', expr)
    out = []
    for t in toks:
        if NUM.match(t):
            out.append(str(int(t.rstrip('u'), 0)))
        elif re.match(r'[A-Za-z_]', t):
            if t in consts:
                out.append(str(consts[t]))
            else:
                return None
        else:
            out.append(t)
    try:
        return eval(''.join(out), {}, {})
    except Exception:
        return None


def file_consts(text):
    consts = {}
    for m in re.finditer(r'constexpr\s+(?:nfs::)?(?:u32|std::uint32_t|int|unsigned|i32|std::int32_t|s32|auto)\s+([^;]*);', text):
        for part in m.group(1).split(','):
            mm = re.match(r'\s*(\w+)\s*=\s*(.+)$', part.strip(), re.S)
            if mm:
                v = evaluate(mm.group(2), consts)
                if v is not None:
                    consts[mm.group(1)] = v
    return consts


def analyse(fname, text):
    consts = file_consts(text)
    results = []
    for (j, i, k, head, body) in fl.functions(text):
        decls = list(fl.FRAME_DECL.finditer(body))
        if not decls:
            continue
        local = dict(consts)
        local.update(file_consts(body))
        # roots: GuestFrame names; fe::Frame's guest.frame()
        sym = {}  # name -> offset from the frame's root, or None (not constant)
        for d in decls:
            if d.group(1) == 'GuestFrame':
                sym[d.group(2)] = 0
        statements = re.split(r'[;{}]', body)
        assigns = []
        for stmt in statements:
            depth, cur, parts = 0, '', []
            for ch in stmt:
                if ch in '([{<':
                    depth += 1
                elif ch in ')]}>':
                    depth -= 1
                if ch == ',' and depth == 0:
                    parts.append(cur)
                    cur = ''
                else:
                    cur += ch
            parts.append(cur)
            for part in parts:
                m = re.match(r'\s*(?:const\s+)?(?:nfs::)?(?:u32|auto|std::uint32_t)?\s*([A-Za-z_]\w*)\s*=\s*(.*)$', part, re.S)
                if m and not m.group(2).startswith('='):
                    assigns.append((m.group(1), m.group(2).strip()))
        changed = True
        while changed:
            changed = False
            for lhs, rhs in assigns:
                if lhs in sym:
                    continue
                r = re.sub(r'\b\w+\.frame\(\)', '__F', rhs)
                toks = [t for t in re.findall(r'[A-Za-z_]\w*', r)]
                bases = [t for t in toks if t in sym or t == '__F']
                if not bases:
                    continue
                if re.search(r'\b\w+\s*\(', re.sub(r'\b\w+\.frame\(\)', '0', rhs)):
                    continue  # a value read through a call
                b = bases[0]
                rest = r.replace(b, '0', 1)
                v = evaluate(rest, local)
                base_off = 0 if b == '__F' else sym[b]
                sym[lhs] = None if (v is None or base_off is None) else base_off + v
                changed = True
        if not sym and not re.search(r'\b\w+\.frame\(\)', body):
            continue
        written = set()   # byte offsets written
        all_written_from = None  # offset from which an unknown callee may have written everything
        events = []
        first_read = None
        handed_first = None
        names = sorted(sym, key=len, reverse=True)
        pat = re.compile(r'\b\w+\.frame\(\)|\b(?:%s)\b' % '|'.join(re.escape(n) for n in names) if names else r'\b\w+\.frame\(\)')
        for m in pat.finditer(body):
            s = m.start()
            after = body[m.end():m.end() + 3]
            if re.match(r'\s*=[^=]', after):
                continue
            line = body[body.rfind('\n', 0, s) + 1:body.find('\n', s)]
            if fl.FRAME_DECL.search(line):
                continue
            callee, open_pos = enclosing_call(body, s)
            if callee is None:
                continue
            args, _ = split_args(body, open_pos)
            idx = None
            for n, (a, b) in enumerate(args):
                if a <= s < b:
                    idx = n
            if idx is None:
                continue
            arg = body[args[idx][0]:args[idx][1]]
            ar = re.sub(r'\b\w+\.frame\(\)', '__F', arg)
            base = None
            for t in re.findall(r'[A-Za-z_]\w*', ar):
                if t in sym or t == '__F':
                    base = t
                    break
            if base is None:
                continue
            boff = 0 if base == '__F' else sym[base]
            rest = ar.replace(base, '0', 1)
            v = evaluate(rest, local)
            off = None if (v is None or boff is None) else boff + v
            core = fl.core_of(callee)
            method = '.' in callee.split('<')[0] and not callee.startswith('fe::') and not callee.startswith('guest::')
            direct = re.match(r'(?:fe::|guest::)?(direct|feCore)\s*<', callee) is not None
            role = None
            size = 4
            if core in ACC_READ or core in ACC_WRITE:
                want = 0 if method else 1
                if core in ('copyDwords',):
                    pass
                if idx == want:
                    role = 'R' if core in ACC_READ else 'W'
                    size = ACC_READ.get(core) or ACC_WRITE.get(core)
                else:
                    continue  # a value argument
            elif core == 'copyDwords':
                cnt = evaluate(body[args[3][0]:args[3][1]], local) if len(args) > 3 else None
                size = 4 * cnt if cnt else 4
                role = 'W' if idx == 1 else 'R'
            elif core == 'copyWords':
                cnt = evaluate(body[args[2][0]:args[2][1]], local) if len(args) > 2 else None
                size = 4 * cnt if cnt else 4
                role = 'W' if idx == 0 else 'R'
            elif core in VEC:
                roles = VEC[core]
                lead = 2 if direct else (1 if core in ('copy3', 'transpose', 'subtractVectors', 'addVectors', 'scaleVector', 'dot', 'length') else 0)
                if core == 'dotOf':
                    lead = 2
                if core in ('copy3',):
                    lead = 1
                if core in ('transpose', 'subtractVectors', 'addVectors', 'scaleVector', 'dot', 'length') and not direct:
                    lead = 2
                k2 = idx - lead
                if 0 <= k2 < len(roles) and roles[k2][0] in 'RW':
                    role = roles[k2][0]
                    size = int(roles[k2][1:])
                else:
                    role = 'H'
            else:
                role = 'H'
            if role == 'W':
                if off is None:
                    all_written_from = -10 ** 9
                else:
                    written.update(range(off, off + size))
            elif role == 'H':
                if handed_first is None and off is not None and not (set(range(off, off + 4)) <= written) \
                        and (all_written_from is None or off < all_written_from):
                    handed_first = (core, off, body[:s].count('\n') + i + 1)
                if off is None:
                    all_written_from = -10 ** 9
                else:
                    all_written_from = off if all_written_from is None else min(all_written_from, off)
            elif role == 'R':
                if off is None:
                    if not written and all_written_from is None and first_read is None:
                        first_read = (core, '?', body[:s].count('\n') + i + 1)
                    continue
                need = set(range(off, off + size))
                if all_written_from is not None and off >= all_written_from:
                    continue
                if not need <= written and first_read is None:
                    first_read = (core, off, body[:s].count('\n') + i + 1)
        if first_read or handed_first:
            results.append(dict(file=fname, line=i + 1, head=head.split('\n')[-1].strip()[:100],
                                read_first=first_read, handed_first=handed_first))
    return results


allres = []
for path in sorted(glob.glob(os.path.join(root, '*.cpp'))):
    fname = os.path.basename(path)
    if only and fname not in only:
        continue
    text = open(path, encoding='utf-8', errors='replace').read().replace('\r\n', '\n')
    allres += analyse(fname, text)
rf = [r for r in allres if r['read_first']]
hf = [r for r in allres if r['handed_first'] and not r['read_first']]
print('functions reading their frame before writing it:', len(rf))
print('functions handing frame bytes they did not write to a callee first:', len(hf))
c = collections.Counter(r['file'] for r in rf)
print(c.most_common(20))
os.makedirs(fl.OUT, exist_ok=True)
json.dump(allres, open(os.path.join(fl.OUT, 'stale.json'), 'w'), indent=1)
for r in rf[:400]:
    print('R', r['file'], r['read_first'][2], r['head'][:70], r['read_first'][:2])
