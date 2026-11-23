"""Reads of a function's own frame before it wrote there, in the original's machine code.

python tools/stack/uninit_x86.py [ADDR...]
  -> diagnostics/stack/uninit_x86.json and a summary.

Every function of nfs3.exe (diagnostics/dead-code/dead.pickle: starts, sizes) is split into
basic blocks and followed along every path (a must-analysis: at a join only what every path
wrote counts).  A local is a byte below the frame pointer ([ebp - X] after `mov ebp, esp`) or
below the stack pointer at entry ([esp + X] with the pushes and subs counted).  Writes: mov,
fst/fstp/fist/fistp, the string moves through edi, pop into it.  Reads: anything else that
names it (and the read half of an add to it).  An address taken (lea) is reported as 'handed'
when its bytes were not written: the callee may fill it (an out-parameter) or read it.
A read of bytes that some path did not write is 'read unset': on that path the function
reads what the call before left on the stack.
"""
import json, os, pickle, sys, collections
import capstone
from capstone import x86
import pefile

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.join(HERE, '..', '..')
OUT = os.path.join(ROOT, 'diagnostics', 'stack')

pe = pefile.PE(os.path.join(ROOT, 'APK', 'gamedata-original-cd', 'nfs3.exe'))
BASE = pe.OPTIONAL_HEADER.ImageBase
D = pickle.load(open(os.path.join(ROOT, 'diagnostics', 'dead-code', 'dead.pickle'), 'rb'))
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True

WRITE_ONLY = {'mov', 'fst', 'fstp', 'fist', 'fistp', 'fnstsw', 'fnstcw', 'fstsw', 'fstcw', 'movsx', 'movzx',
              'seta', 'setae', 'setb', 'setbe', 'sete', 'setne', 'setg', 'setge', 'setl', 'setle', 'sets', 'setns',
              'setp', 'setnp', 'seto', 'setno', 'fbstp', 'pop', 'lea'}
JUMPS = {'jmp', 'je', 'jne', 'ja', 'jae', 'jb', 'jbe', 'jg', 'jge', 'jl', 'jle', 'js', 'jns', 'jp', 'jnp', 'jo',
         'jno', 'jcxz', 'jecxz', 'loop', 'loope', 'loopne'}


def ret_pops():
    """Each function's `ret n`: what it pops of its caller's pushes."""
    pops = {}
    for s in D['starts']:
        size = D['sizes'].get(s)
        if not size:
            continue
        code = pe.get_data(s - BASE, size)
        n = None
        for i in md.disasm(code, s):
            if i.mnemonic in ('ret', 'retn'):
                n = i.operands[0].imm if i.operands else 0
        if n is not None:
            pops[s] = n
    return pops


RET_POPS = {}


def analyse(start, size):
    code = pe.get_data(start - BASE, size)
    ins = list(md.disasm(code, start))
    if not ins:
        return None
    by_addr = {i.address: k for k, i in enumerate(ins)}
    # esp relative to entry before each instruction, along the text (good enough for Watcom code)
    esp = 0
    ebp = None  # ebp's value relative to entry esp, once `mov ebp, esp`
    pre = []
    pushed = 0  # bytes pushed since the last call: a stack-argument callee pops them (ret n)
    for k, i in enumerate(ins):
        pre.append((esp, ebp))
        m, ops = i.mnemonic, i.operands
        if m == 'push':
            esp -= 4
            pushed += 4
        elif m == 'pop':
            esp += 4
            pushed = max(0, pushed - 4)
            if ops and ops[0].type == x86.X86_OP_REG and i.reg_name(ops[0].reg) == 'ebp':
                ebp = None
        elif m in ('sub', 'add') and len(ops) == 2 and ops[0].type == x86.X86_OP_REG and                 i.reg_name(ops[0].reg) == 'esp' and ops[1].type == x86.X86_OP_IMM:
            esp += -ops[1].imm if m == 'sub' else ops[1].imm
            if m == 'sub':
                pushed += ops[1].imm  # room for a float argument (sub esp, 4; fstp [esp])
        elif m == 'mov' and len(ops) == 2 and ops[0].type == x86.X86_OP_REG and ops[1].type == x86.X86_OP_REG                 and i.reg_name(ops[0].reg) in ('ebp', 'esp'):
            dst, src = i.reg_name(ops[0].reg), i.reg_name(ops[1].reg)
            if dst == 'ebp' and src == 'esp':
                ebp = esp
            elif dst == 'esp' and src == 'ebp' and ebp is not None:
                esp = ebp
            elif dst == 'ebp':
                ebp = None
        elif m == 'call':
            # The callee's own `ret n` where it is known, else (an import, a pointer) the
            # arguments pushed since the last call, unless the caller pops them itself.
            pops = None
            if ops and ops[0].type == x86.X86_OP_IMM:
                pops = RET_POPS.get(ops[0].imm)
            nxt = ins[k + 1] if k + 1 < len(ins) else None
            caller_pops = nxt is not None and nxt.mnemonic == 'add' and len(nxt.operands) == 2 and                 nxt.operands[0].type == x86.X86_OP_REG and nxt.reg_name(nxt.operands[0].reg) == 'esp'
            if pops is None:
                pops = 0 if caller_pops else pushed
            esp += pops
            pushed = 0
        if m in ('sub', 'add') and len(ops) == 2 and ops[0].type == x86.X86_OP_REG and                 i.reg_name(ops[0].reg) == 'ebp' and ops[1].type == x86.X86_OP_IMM and ebp is not None:
            # the frame pointer moved into the frame (sub ebp, 0x7e: short displacements reach it all)
            ebp += -ops[1].imm if m == 'sub' else ops[1].imm
        elif m not in ('push', 'pop', 'mov', 'call'):
            # ebp put to another use (a pointer, the MMX mixers' accumulator): no frame through it
            _, written = i.regs_access()
            if any(i.reg_name(r) == 'ebp' for r in written):
                ebp = None
    floor = min((e for e, _ in pre), default=0)
    # blocks
    leaders = {ins[0].address}
    for k, i in enumerate(ins):
        if i.mnemonic in JUMPS or i.mnemonic in ('ret', 'retn'):
            if k + 1 < len(ins):
                leaders.add(ins[k + 1].address)
            if i.mnemonic in JUMPS and i.operands and i.operands[0].type == x86.X86_OP_IMM:
                t = i.operands[0].imm
                if t in by_addr:
                    leaders.add(t)
    order = sorted(leaders)
    blocks = {}
    for n, a in enumerate(order):
        k = by_addr[a]
        end = by_addr[order[n + 1]] if n + 1 < len(order) else len(ins)
        blocks[a] = (k, end)
    succ = {}
    for a, (k, end) in blocks.items():
        last = ins[end - 1]
        s = []
        if last.mnemonic in JUMPS and last.operands and last.operands[0].type == x86.X86_OP_IMM:
            if last.operands[0].imm in blocks:
                s.append(last.operands[0].imm)
            if last.mnemonic != 'jmp' and end < len(ins):
                s.append(ins[end].address)
        elif last.mnemonic in ('ret', 'retn') or (last.mnemonic == 'jmp'):
            pass
        elif end < len(ins):
            s.append(ins[end].address)
        succ[a] = s

    def local_of(i, k, op):
        """(offset from entry esp, size) of a memory operand naming a local, else None."""
        if op.type != x86.X86_OP_MEM:
            return None
        mem = op.mem
        if mem.index != 0:
            return None
        base = i.reg_name(mem.base) if mem.base else None
        esp_k, ebp_k = pre[k]
        if base == 'ebp' and ebp_k is not None:
            off = ebp_k + mem.disp
        elif base == 'esp':
            off = esp_k + mem.disp
        else:
            return None
        if off >= 0:
            return None  # arguments and the return address: the caller's
        return off, op.size or 4

    def effects(k):
        """[(kind, off, size)] of instruction k: 'R' read, 'W' write, 'H' address handed."""
        i = ins[k]
        m = i.mnemonic
        ops = list(i.operands)
        out = []
        if m == 'lea' and len(ops) == 2:
            l = local_of(i, k, ops[1])
            if l:
                # the object handed: up to the next one whose address is taken above it (its
                # fields may be named one by one), else to the top of the frame
                above = [o for o in handed_at if o > l[0]]
                out.append(('H', l[0], (min(above) if above else 0) - l[0]))
            return out
        if m in ('movsd', 'movsb', 'movsw', 'stosd', 'stosb', 'stosw'):
            return out  # through edi/esi: handled as handed by the lea before
        if m == 'push':
            if ops:
                l = local_of(i, k, ops[0])
                if l:
                    out.append(('R', l[0], l[1]))
            esp_k = pre[k][0]
            if esp_k - 4 < 0:
                out.append(('W', esp_k - 4, 4))  # the pushed word's slot
            return out
        if m == 'pop' and ops:
            l = local_of(i, k, ops[0])
            if l:
                out.append(('W', l[0], l[1]))
            return out
        for n, op in enumerate(ops):
            l = local_of(i, k, op)
            if not l:
                continue
            if n == 1 and m == 'mov' and ops[0].type == x86.X86_OP_REG and l[1] == 4 and k + 1 < len(ins):
                # mov reg, [x - 2]; sar reg, 16: a short's sign-extended load, the low bytes dropped
                nxt = ins[k + 1]
                if nxt.mnemonic in ('sar', 'shr') and len(nxt.operands) == 2 and                         nxt.operands[0].type == x86.X86_OP_REG and nxt.operands[0].reg == ops[0].reg and                         nxt.operands[1].type == x86.X86_OP_IMM and nxt.operands[1].imm in (16, 24):
                    drop = nxt.operands[1].imm // 8
                    out.append(('R', l[0] + drop, 4 - drop))
                    continue
            if n == 0 and m in WRITE_ONLY:
                out.append(('W', l[0], l[1]))
            elif n == 0 and m in ('cmp', 'test', 'fcom', 'fcomp', 'fld', 'fild', 'fadd', 'fsub', 'fmul', 'fdiv',
                                  'fsubr', 'fdivr', 'fiadd', 'fimul', 'ficom', 'ficomp', 'fisub', 'fidiv', 'bt',
                                  'fldcw', 'fucom', 'fucomp', 'fsubp', 'faddp', 'fmulp', 'fdivp'):
                out.append(('R', l[0], l[1]))
            elif n == 0:
                out.append(('R', l[0], l[1]))
                out.append(('W', l[0], l[1]))
            else:
                out.append(('R', l[0], l[1]))
        return out

    # every local whose address the function takes: where the objects it hands begin
    handed_at = set()
    for k, i in enumerate(ins):
        if i.mnemonic == 'lea' and len(i.operands) == 2:
            l = local_of(i, k, i.operands[1])
            if l:
                handed_at.add(l[0])
    # must-written sets per block entry
    ALL = None
    inset = {a: ALL for a in blocks}
    inset[ins[0].address] = frozenset()
    work = [ins[0].address]
    outset = {}
    while work:
        a = work.pop()
        cur = set(inset[a])
        k, end = blocks[a]
        for j in range(k, end):
            for kind, off, sz in effects(j):
                if kind in ('W', 'H'):
                    cur.update(range(off, off + sz))
        res = frozenset(cur)
        if outset.get(a) == res:
            continue
        outset[a] = res
        for s in succ[a]:
            new = res if inset[s] is None else (inset[s] & res)
            if inset[s] is None or new != inset[s] or s not in outset:
                inset[s] = new
                work.append(s)
    reads, handed = [], []
    for a, (k, end) in blocks.items():
        if inset[a] is None:
            continue  # unreached
        cur = set(inset[a])
        for j in range(k, end):
            for kind, off, sz in effects(j):
                need = set(range(off, off + sz))
                if kind == 'R' and not need <= cur:
                    reads.append((ins[j].address, off, sz, ins[j].mnemonic + ' ' + ins[j].op_str))
                if kind == 'H' and not need <= cur:
                    handed.append((ins[j].address, off))
                if kind in ('W', 'H'):
                    cur.update(need)
    return reads, handed


def main(only):
    RET_POPS.update(ret_pops())
    starts = D['starts']
    sizes = D['sizes']
    dead = set(D.get('dead', ()))
    results = {}
    for s in sorted(starts):
        if only and s not in only:
            continue
        if s in dead and not only:
            continue
        sz = sizes.get(s)
        if not sz:
            continue
        try:
            r = analyse(s, sz)
        except Exception as e:  # odd bytes
            continue
        if r and r[0]:
            results[hex(s)] = {'reads': [(hex(a), off, sz, t) for a, off, sz, t in r[0]],
                               'handed': len(r[1])}
    os.makedirs(OUT, exist_ok=True)
    json.dump(results, open(os.path.join(OUT, 'uninit_x86.json'), 'w'), indent=1)
    print('functions reading a local some path did not write:', len(results))
    for f, v in list(results.items())[:400]:
        print(f, len(v['reads']), v['reads'][0][3], '...' if len(v['reads']) > 1 else '')


if __name__ == '__main__':
    main({int(a, 16) for a in sys.argv[1:]})
