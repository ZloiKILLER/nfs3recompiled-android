"""Functions whose Guest has no frame though something they call works in it.

python tools/stack/frame_users.py src/nfs3hp

A helper that takes its caller's Guest and reads guest.frame() works in the caller's frame; so does
a function that hands its Guest on to such a helper.  The closure of those over the call graph
(names, so it errs on the side of more) gives every function that needs a frame from whoever makes
the Guest.  A function that makes its own Guest (Guest g(app, ts)), declares no frame and calls into
that closure is broken: guest.frame() is 0 there.
"""
import glob, os, re, sys, collections
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import frames as fl

root = sys.argv[1]


def strip(t):
    t = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)


funcs = []  # (file, line, name, body, declares_frame, own_guests)
for p in sorted(glob.glob(os.path.join(root, '*.cpp'))):
    t = strip(open(p, encoding='utf-8', errors='replace').read().replace('\r\n', '\n'))
    for (j, i, k, head, body) in fl.functions(t):
        h = head.replace('\n', ' ')
        m = re.findall(r'(?:::)?([A-Za-z_]\w*)\s*\(', h)
        if not m:
            continue
        name = m[0]
        declares = bool(fl.FRAME_DECL.search(body))
        own = re.findall(r'\bGuest\s+(\w+)\s*\(\s*app\s*,\s*ts\s*\)', body)
        funcs.append((os.path.basename(p), i + 1, name, body, declares, own))
uses = {f[2] for f in funcs if re.search(r'\b\w+\.frame\(\)', f[3]) and not f[4]}
# closure: functions without a frame of their own that call one of them
changed = True
while changed:
    changed = False
    for f in funcs:
        if f[4] or f[2] in uses:
            continue
        calls = set(re.findall(r'\b([A-Za-z_]\w*)\s*(?:<[^<>;]*>)?\s*\(', f[3]))
        if calls & uses:
            uses.add(f[2])
            changed = True
broken = []
for f in funcs:
    if f[4] or not f[5]:
        continue
    calls = set(re.findall(r'\b([A-Za-z_]\w*)\s*(?:<[^<>;]*>)?\s*\(', f[3]))
    direct_frame = re.search(r'\b(?:%s)\.frame\(\)' % '|'.join(map(re.escape, f[5])), f[3])
    hit = calls & uses
    if direct_frame or hit:
        broken.append((f[0], f[1], f[2], sorted(hit)[:4], bool(direct_frame)))
print('functions that work in their caller\'s frame:', len(uses))
print('functions that make their own Guest, declare no frame, and need one:', len(broken))
for b in broken:
    print(*b)
