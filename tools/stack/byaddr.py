"""Calls by address with a constant target in the port's code, and what is registered there.

python tools/stack/byaddr.py src/nfs3hp  -> diagnostics/stack/byaddr.json and a summary

A call by address (callAt, fx::callAt, callHeld, pointerCall, ...; viaCore, viaValue and coreAt
are direct calls already) whose target
is a literal or a constant of the file goes through App::callAddress to the thunk registered at that
address (disassembly/nfs3hp.cpp registerMethod), which unpacks the registers and the stack into its
core.  Each such call can become a direct call of the core.
"""
import glob, json, os, re, sys, collections

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import importlib.util  # noqa: E402
_spec = importlib.util.spec_from_file_location('stale_consts', os.path.join(HERE, 'stale.py'))
_src = open(os.path.join(HERE, 'stale.py'), encoding='utf-8').read()
_ns = {'__name__': 'stale_consts', '__file__': os.path.join(HERE, 'stale.py')}
exec(compile(_src[:_src.index('allres = []')], 'stale.py', 'exec'), _ns)
file_consts, evaluate = _ns['file_consts'], _ns['evaluate']

root = sys.argv[1]
OUT = os.path.join(HERE, '..', '..', 'diagnostics', 'stack')
reg = {}
for m in re.finditer(r'registerMethod\(0x([0-9a-fA-F]+),\s*\{"([^"]*)",\s*&([\w:]+)\}',
                     open(os.path.join(root, 'disassembly', 'nfs3hp.cpp'), encoding='utf-8', errors='replace').read()):
    reg[int(m.group(1), 16)] = (m.group(2), m.group(3))

CALL = re.compile(r'\b((?:fx::|fe::|guest::)?(?:callAt|callHeld|pointerCall|watcomEax|watcomFloat|callByAddress)|callAddress)\s*(<[^<>;]*>)?\s*\(')
sites = []
for p in sorted(glob.glob(os.path.join(root, '*.cpp'))):
    t = open(p, encoding='utf-8', errors='replace').read().replace('\r\n', '\n')
    consts = file_consts(t)
    for m in CALL.finditer(t):
        line = t[:m.start()].count('\n') + 1
        # the arguments up to the closing paren
        depth, i, args, cur = 0, m.end() - 1, [], ''
        while i < len(t):
            c = t[i]
            if c in '([{':
                depth += 1
                if depth == 1:
                    i += 1
                    continue
            elif c in ')]}':
                depth -= 1
                if depth == 0:
                    args.append(cur)
                    break
            if c == ',' and depth == 1:
                args.append(cur)
                cur = ''
            else:
                cur += c
            i += 1
        name = m.group(1)
        target = None
        tmpl = m.group(2)
        if tmpl:
            tv = evaluate(tmpl.strip('<>').split(',')[0], consts)
            if tv is not None:
                target = tv
        if target is None:
            # the first argument that evaluates to an address in the code
            for a in args[:3]:
                v = evaluate(a.strip(), consts)
                if v is not None and 0x401000 <= v < 0x534000:
                    target = v
                    break
        if target is None:
            continue
        sites.append({'file': os.path.basename(p), 'line': line, 'helper': name, 'target': hex(target),
                      'registered': reg.get(target, (None, None))[0], 'thunk': reg.get(target, (None, None))[1],
                      'text': t[m.start():m.start() + 120].split('\n')[0]})
os.makedirs(OUT, exist_ok=True)
json.dump(sites, open(os.path.join(OUT, 'byaddr.json'), 'w'), indent=1)
print('constant-target calls by address:', len(sites))
print('by helper:', collections.Counter(s['helper'] for s in sites).most_common())
print('distinct targets:', len({s['target'] for s in sites}),
      ' not registered:', len({s['target'] for s in sites if not s['registered']}))
print('by file:', collections.Counter(s['file'] for s in sites).most_common(25))
print('targets most called:', collections.Counter(f"{s['target']} {s['registered']}" for s in sites).most_common(25))
