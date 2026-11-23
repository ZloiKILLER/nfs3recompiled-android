"""Which registered addresses can still be called by address.

python tools/stack/registry_reach.py src/nfs3hp  -> diagnostics/stack/registry_reach.json and a summary

All of the game's code is C++ now; a function is called by its address only through a pointer
somewhere: in the game's data (a relocation of nfs3.exe in a data section: tables, callbacks,
handlers), in the port's code as a value (an address literal or a constant of one handed on --
not the address a direct call names in its template, guest::direct<0x..., core>), or as the target
of a call by address that is left (byaddr.py).  And the entry, cstart_.  The rest of the registry
(disassembly/nfs3hp.cpp) is not reachable by address any more.
"""
import glob, json, os, re, sys, collections
import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..', '..')
root = sys.argv[1]
OUT = os.path.join(ROOT, 'diagnostics', 'stack')
CODE_LO, CODE_HI = 0x401000, 0x401000 + 1257472
ENTRY = 0x4f7fa0

reg = {}
for m in re.finditer(r'registerMethod\(0x([0-9a-fA-F]+),\s*\{"([^"]*)",\s*&([\w:]+)\}',
                     open(os.path.join(root, 'disassembly', 'nfs3hp.cpp'), encoding='utf-8', errors='replace').read()):
    reg[int(m.group(1), 16)] = (m.group(2), m.group(3))

# 1. relocations in the data
pe = pefile.PE(os.path.join(ROOT, 'APK', 'gamedata-original-cd', 'nfs3.exe'))
base = pe.OPTIONAL_HEADER.ImageBase
data_refs, code_refs = collections.Counter(), collections.Counter()
for block in pe.DIRECTORY_ENTRY_BASERELOC:
    for e in block.entries:
        if e.type != 3:
            continue
        site = base + e.rva
        value = pe.get_dword_at_rva(e.rva)
        if value in reg:
            (code_refs if CODE_LO <= site < CODE_HI else data_refs)[value] += 1

# 2. the port's code: address values, not a direct call's template address
DIRECT_LIKE = r'(?:direct|feCore|coreAt|coreDone|viaCore|viaValue|loaded|directKept|menuCore|asCore)'


def strip_comments(t):
    t = re.sub(r'/\*.*?\*/', lambda m: re.sub(r'[^\n]', ' ', m.group(0)), t, flags=re.S)
    return re.sub(r'//[^\n]*', '', t)


port_values = collections.defaultdict(list)
const_names = {}
texts = {}
for p in sorted(glob.glob(os.path.join(root, '*.cpp')) + glob.glob(os.path.join(root, '*.h'))):
    t = strip_comments(open(p, encoding='utf-8', errors='replace').read().replace('\r\n', '\n'))
    texts[p] = t
    for m in re.finditer(r'\b(k\w+|[A-Z]\w*)\s*=\s*(?:u32\()?\s*0x0*([0-9a-fA-F]{6})u?\b', t):
        v = int(m.group(2), 16)
        if v in reg:
            const_names.setdefault(m.group(1), set()).add(v)
template_arg = re.compile(r'\b' + DIRECT_LIKE + r'\s*<\s*$')
# Any template naming an address and then the function it calls -- name<0x..., ns::core> -- is a
# direct call that keeps the address for its trace (go, plain, core, typed, callCore, ...), and the
# GAME_DIRECT macro's first argument likewise.
direct_template = re.compile(r'<\s*$')
direct_after = re.compile(r'\s*,\s*&?[A-Za-z_][\w:]*(?:<[^<>;()]*>)?\s*>')
game_direct = re.compile(r'\bGAME_DIRECT\s*\(\s*$')
for p, t in texts.items():
    for m in re.finditer(r'\b0x0*([0-9a-fA-F]{6})u?\b', t):
        v = int(m.group(1), 16)
        if v not in reg:
            continue
        before = t[max(0, m.start() - 60):m.start()]
        if template_arg.search(before) or game_direct.search(before):
            continue
        if direct_template.search(before) and direct_after.match(t, m.end()):
            continue
        # a constant's own definition is not a use
        if re.search(r'\b(k\w+|[A-Z]\w*)\s*=\s*(?:u32\()?\s*$', before):
            continue
        port_values[v].append(os.path.basename(p))
    for name, values in const_names.items():
        for m in re.finditer(r'\b%s\b' % re.escape(name), t):
            before = t[max(0, m.start() - 60):m.start()]
            after = t[m.end():m.end() + 3]
            if template_arg.search(before) or game_direct.search(before) or re.match(r'\s*=[^=]', after):
                continue
            if direct_template.search(before) and direct_after.match(t, m.end()):
                continue
            for v in values:
                port_values[v].append(os.path.basename(p) + ':' + name)

# 3. calls by address left
left = set()
try:
    for s in json.load(open(os.path.join(OUT, 'byaddr.json'))):
        left.add(int(s['target'], 16))
except FileNotFoundError:
    pass

keep = {ENTRY} | set(data_refs) | set(port_values) | left
keep &= set(reg)
drop = sorted(set(reg) - keep)
os.makedirs(OUT, exist_ok=True)
json.dump({'keep': sorted(keep), 'drop': drop,
           'why': {hex(a): (['data'] if a in data_refs else []) + (['port'] if a in port_values else []) +
                   (['byaddr'] if a in left else []) + (['entry'] if a == ENTRY else []) for a in sorted(keep)},
           'names': {hex(a): reg[a][0] for a in reg}}, open(os.path.join(OUT, 'registry_reach.json'), 'w'), indent=1)
print('registered:', len(reg))
print('reachable by address:', len(keep), ' (data', len(set(data_refs) & keep), ' port values', len(set(port_values) & keep),
      ' calls left', len(left & keep), ')')
print('not reachable any more:', len(drop), ' of them referenced only from the original code:',
      len([a for a in drop if a in code_refs]))
