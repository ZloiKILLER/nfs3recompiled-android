"""python tools/stack/match_port.py ADDR...: where the port has each original function, and whether it keeps a frame."""
import glob, os, re, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import frames as fl
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..', '..', 'src', 'nfs3hp')
funcs = []
for p in sorted(glob.glob(os.path.join(ROOT, '*.cpp'))):
    t = open(p, encoding='utf-8', errors='replace').read().replace('\r\n', '\n')
    lines = t.split('\n')
    for (j, i, k, head, body) in fl.functions(t):
        c, com = j - 1, []
        while c >= 0 and (lines[c].strip().startswith(('*', '/*', '//')) or lines[c].strip().endswith('*/')):
            com.append(lines[c])
            c -= 1
        has = bool(fl.FRAME_DECL.search(body)) or bool(re.search(r'\.frame\(\)', body))
        funcs.append((os.path.basename(p), i + 1, head, '\n'.join(com), has, 'Args& args' in head))
for a in sys.argv[1:]:
    n = int(a, 16)
    pat = re.compile(r'\b(?:sub_|0x)0*%x\b' % n)
    hits = [x for x in funcs if (pat.search(x[3]) or pat.search(x[2])) and not x[5]]
    print(a, '; '.join(f"{x[0]}:{x[1]}{' FRAME' if x[4] else ''}" for x in hits) or 'not found')
