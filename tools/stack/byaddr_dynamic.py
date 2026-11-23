"""Calls by address whose target comes from the game's data (a function pointer), grouped.

python tools/stack/byaddr_dynamic.py src/nfs3hp  -> diagnostics/stack/byaddr_dynamic.json and a summary

Every helper that ends in App::callAddress / guest::pointerCall is a call by address: callAt,
fx::callAt, callHeld, pointerCall, Guest::call (guest.call / g.call), callGame, callPointer, callTo,
GAME(...).  Those whose target is not a constant read a pointer out of the arena; the expression
that reads it names the family (a table's slot, a record's field).
"""
import glob, json, os, re, sys, collections

HERE = os.path.dirname(os.path.abspath(__file__))
root = sys.argv[1]
OUT = os.path.join(HERE, '..', '..', 'diagnostics', 'stack')
CALL = re.compile(r'(?<![\w.])((?:fx::|fe::|guest::)?(?:callAt|callHeld|pointerCall|callGame|callPointer|callTo)'
                  r'|\w+\.call|GAME)\s*\(')


def strip(t):
    t = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)


def args_of(t, open_pos):
    depth, i, args, cur = 0, open_pos, [], ''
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
                args.append(cur.strip())
                return args
        if c == ',' and depth == 1:
            args.append(cur.strip())
            cur = ''
        else:
            cur += c
        i += 1
    return args


sites = []
for p in sorted(glob.glob(os.path.join(root, '*.cpp')) + glob.glob(os.path.join(root, '*.h'))):
    raw = open(p, encoding='utf-8', errors='replace').read().replace('\r\n', '\n')
    t = strip(raw)
    for m in CALL.finditer(t):
        # skip the helpers' own definitions
        line_start = t.rfind('\n', 0, m.start()) + 1
        line = t[line_start:t.find('\n', m.start())]
        if re.match(r'\s*(?:inline\s+|static\s+)?(?:[\w:<>]+\s+)+[\w:]*' + re.escape(m.group(1).split('.')[-1]) + r'\s*\(', line) \
                and '{' not in line and line.rstrip().endswith((')', ',')):
            continue
        if re.match(r'\s*(?:template|inline|static|nfs::u32|u32|bool|std::optional)', line) and \
                re.search(r'\b' + re.escape(m.group(1).split('.')[-1]) + r'\s*\([^)]*\b(?:App|Guest|ThreadState)\b[^)]*\w+\s*[,)]', line):
            continue
        a = args_of(t, m.end() - 1)
        helper = m.group(1)
        # the target: the first argument that is neither the app, ts, guest nor a held set
        target = None
        for x in a:
            if re.fullmatch(r'(?:app|ts|guest|g|h|m|e|at|guest\.app\(\)|guest\.ts\(\)|g\.app\(\)|g\.ts\(\)|ebp|esp|frame)', x):
                continue
            target = x
            break
        if target is None:
            continue
        if re.fullmatch(r'(?:0x[0-9a-fA-F]+u?|k[A-Z]\w*)', target):
            continue  # constant: byaddr.py's
        fam = re.sub(r'\b0x[0-9a-fA-F]+\b', 'N', target)
        fam = re.sub(r'\b\d+\b', 'N', fam)
        sites.append({'file': os.path.basename(p), 'line': raw[:m.start()].count('\n') + 1, 'helper': helper,
                      'target': target, 'family': fam})
os.makedirs(OUT, exist_ok=True)
json.dump(sites, open(os.path.join(OUT, 'byaddr_dynamic.json'), 'w'), indent=1)
print('calls by address with a target from data:', len(sites))
print('by helper:', collections.Counter(s['helper'] for s in sites).most_common(12))
print('by file:', collections.Counter(s['file'] for s in sites).most_common(20))
fams = collections.Counter(s['family'] for s in sites)
print('families (target expressions):', len(fams))
for f, n in fams.most_common(40):
    print(f'{n:4d}  {f}')
