"""python tools/stack/show_x86.py ADDR [FROM TO]: the function's listing, the reads uninit_x86 flags marked."""
import sys, json, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import uninit_x86 as u
a = int(sys.argv[1], 16)
u.RET_POPS.update(u.ret_pops())
reads, handed = u.analyse(a, u.D['sizes'][a])
flag = {int(r[0]) for r in reads}
lo = int(sys.argv[2], 16) if len(sys.argv) > 2 else 0
hi = int(sys.argv[3], 16) if len(sys.argv) > 3 else 1 << 32
for i in u.md.disasm(u.pe.get_data(a - u.BASE, u.D['sizes'][a]), a):
    if lo <= i.address < hi:
        print('>>' if i.address in flag else '  ', hex(i.address), i.mnemonic, i.op_str)
