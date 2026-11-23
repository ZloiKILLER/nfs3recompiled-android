"""Frames that only keep the original's stack layout, removed.

python tools/stack/drop_layout.py src/nfs3hp [--dry]

A frame (fe::Frame, GuestFrame, Frame) whose function never names it nor takes guest.frame()
only moves ts.sp so the callees' frames lie where the original's did.  Since the reads of
leftovers are explicit (uninit_x86.py, handoff), nothing reads what lies where; the frame goes.
A function with several frames loses them all when none is named.  Comments do not count.
Kept, to be done by hand: functions that touch ts.sp themselves, push words (Pushed), or hand
their Guest to a helper that takes guest.frame() (the helper works in its caller's frame).
The Guest the frame was made on goes too when nothing else uses it.
"""
import glob, os, re, sys, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import frames as fl

root = sys.argv[1]
DRY = '--dry' in sys.argv
RELATIVE = '--relative' in sys.argv
DECL = re.compile(r'^[ \t]*(?:const\s+)?(?:fe::)?(GuestFrame|Frame)\s+(\w+)\s*\(([^;]*)\);[^\n]*\n', re.M)


def strip_comments(text):
    text = re.sub(r'/\*.*?\*/', lambda m: ' ' * len(m.group(0)), text, flags=re.S)
    return re.sub(r'//[^\n]*', '', text)


def own_name(head):
    """The function's own name: the identifier before its parameter list."""
    m = re.findall(r'(?:::)?([A-Za-z_]\w*)\s*\(', head)
    return m[0] if m else None


def helpers_using_frame():
    """Functions that work in their caller's frame: those reading guest.frame() with no frame of their
    own, and -- the closure over the call graph -- those with no frame of their own that call one
    (dim() under openHud() under the HUD screens' openers: a frame removed above the chain breaks it)."""
    names = set()
    bodies = []
    for p in glob.glob(os.path.join(root, '*.cpp')) + glob.glob(os.path.join(root, '*.h')):
        t = open(p, encoding='utf-8', errors='replace').read().replace('\r\n', '\n')
        for (j, i, k, head, body) in fl.functions(t):
            code = strip_comments(body)
            n = own_name(head.split('\n')[0] if '(' in head.split('\n')[0] else head)
            if not n:
                continue
            own_frame = bool(fl.FRAME_DECL.search(code))
            bodies.append((n, code, own_frame))
            if re.search(r'\b\w+\.frame\(\)', code) and not own_frame:
                names.add(n)
    names.discard('frame')
    changed = True
    while changed:
        changed = False
        for n, code, own_frame in bodies:
            if own_frame or n in names:
                continue
            if set(re.findall(r'\b([A-Za-z_]\w*)\s*(?:<[^<>;]*>)?\s*\(', code)) & names:
                names.add(n)
                changed = True
    return names


H = helpers_using_frame()
stats = collections.Counter()
skipped = collections.Counter()
for p in sorted(glob.glob(os.path.join(root, '*.cpp'))):
    raw = open(p, encoding='utf-8', errors='replace', newline='').read()
    crlf = '\r\n' in raw
    t = raw.replace('\r\n', '\n')
    funcs = fl.functions(t)
    lines = t.split('\n')
    starts = [0]
    for ln in lines:
        starts.append(starts[-1] + len(ln) + 1)
    edits = []
    for (j, i, k, head, body) in funcs:
        decls = list(DECL.finditer(body))
        if not decls:
            continue
        # the body without its comments and without the frames' own declarations
        rest = body
        for d in reversed(decls):
            rest = rest[:d.start()] + '\n' + rest[d.end():]
        rest = strip_comments(rest)
        names = [d.group(2) for d in decls]
        if any(re.search(r'\b%s\b' % re.escape(n), rest) for n in names) or re.search(r'\b\w+\.frame\(\)', rest):
            if len(decls) > 1:
                skipped['several frames, one used'] += 1
            continue  # used: not layout only
        # ts.sp itself, and words pushed under it, are relative to where esp is: a frame above them
        # going moves them all together, so with --relative (once the leftovers were proved,
        # uninit_x86.py) only absolute moves of esp (ts.sp = ..., -=, +=) keep the frame.
        if re.search(r'\bts_?\.sp\s*[-+]?=(?!=)', rest):
            skipped['moves ts.sp'] += 1
            continue
        if re.search(r'\bts_?\.sp\s*\+', rest):
            skipped['reaches into its frame (ts.sp +)'] += 1  # an address inside the frame it would lose
            continue
        if not RELATIVE and re.search(r'\bts_?\.sp\b', rest):
            skipped['touches ts.sp'] += 1
            continue
        if not RELATIVE and re.search(r'\bPushed\b|\bpushed\.', rest):
            skipped['pushes words'] += 1
            continue
        calls = set(re.findall(r'\b([A-Za-z_]\w*)\s*(?:<[^<>;]*>)?\s*\(', rest))
        if calls & H:
            skipped['helper uses the frame'] += 1
            continue
        for d in decls:
            edits.append((starts[i] + d.start(), starts[i] + d.end()))
            stats['frames'] += 1
        guests = set()
        for d in decls:
            g = re.match(r'\s*(\w+)\s*,', d.group(3))
            if 'fe::' in d.group(0) and g:
                guests.add(g.group(1))
        for g in guests:
            gdecl = re.search(r'^[ \t]*(?:const\s+)?Guest\s+%s\s*\(\s*app\s*,\s*ts\s*\);[ \t]*\n' % g, body, re.M)
            if not gdecl:
                continue
            others = strip_comments(rest.replace(gdecl.group(0), '\n', 1))
            if not re.search(r'\b%s\b' % g, others):
                edits.append((starts[i] + gdecl.start(), starts[i] + gdecl.end()))
                stats['guest too'] += 1
    if edits:
        stats['files'] += 1
        if not DRY:
            for a, b in sorted(edits, reverse=True):
                t = t[:a] + t[b:]
            if crlf:
                t = t.replace('\n', '\r\n')
            open(p, 'w', encoding='utf-8', newline='').write(t)
print(dict(stats))
print('kept:', dict(skipped))
print("helpers that take their caller's frame:", len(H))
