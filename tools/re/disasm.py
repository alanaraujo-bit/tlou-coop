"""Disassemble tlou-i.exe around a file offset or RVA. Usage: dis.py <exe> <off|rva:0x..> [before] [count]"""
import sys
import capstone
import pefile

exe = sys.argv[1]
where = sys.argv[2]
before = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0x40
count = int(sys.argv[4], 0) if len(sys.argv) > 4 else 40

pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
if where.startswith("rva:"):
    rva = int(where[4:], 16)
    off = pe.get_offset_from_rva(rva)
else:
    off = int(where, 16)
    rva = pe.get_rva_from_offset(off)
data = pe.__data__
start = off - before
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_64)
md.detail = False
n = 0
for ins in md.disasm(bytes(data[start:start + before + count * 15]), base + rva - before):
    mark = "=>" if ins.address == base + rva else "  "
    print(f"{mark} {ins.address:#x} (rva {ins.address - base:#x}): {ins.mnemonic} {ins.op_str}")
    n += 1
    if n >= count + before // 4:
        break

