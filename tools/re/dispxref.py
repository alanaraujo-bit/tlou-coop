"""List instructions in .text whose memory operand displacement equals DISP. usage: dispxref.py <exe> <hexdisp>"""
import re
import struct
import sys

import capstone
import pefile

pe = pefile.PE(sys.argv[1], fast_load=True)
disp = int(sys.argv[2], 16)
d = pe.__data__
base = pe.OPTIONAL_HEADER.ImageBase
text = [s for s in pe.sections if s.Name.startswith(b".text")][0]
tb = d[text.PointerToRawData:text.PointerToRawData + text.SizeOfRawData]
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
md.detail = True
seen = set()
for m in re.finditer(re.escape(struct.pack("<i", disp)), tb):
    # the disp32 sits 2..6 bytes into the instruction; try each start
    for back in range(2, 8):
        st = m.start() - back
        if st < 0 or st in seen:
            continue
        ins = next(md.disasm(tb[st:st + 15], base + text.VirtualAddress + st), None)
        if not ins or ins.size < back + 4:
            continue
        ok = any(op.type == capstone.x86.X86_OP_MEM and op.mem.disp == disp for op in ins.operands)
        if ok:
            seen.add(st)
            print(f"{ins.address - base:#x}: {ins.mnemonic} {ins.op_str}")
            break
