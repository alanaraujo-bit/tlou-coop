"""Find code that references a string (RIP-relative LEA). usage: strxref.py <exe> "<substring>" """
import re
import struct
import sys

import pefile

pe = pefile.PE(sys.argv[1], fast_load=True)
d = pe.__data__
needle = sys.argv[2].encode()
text = [s for s in pe.sections if s.Name.startswith(b".text")][0]
tb = d[text.PointerToRawData:text.PointerToRawData + text.SizeOfRawData]
targets = {}
for m in re.finditer(re.escape(needle), d):
    s = d.rfind(b"\x00", 0, m.start()) + 1
    try:
        targets[pe.get_rva_from_offset(s)] = d[s:d.find(b"\x00", s)].decode("latin1")
    except Exception:
        pass
for rva, text_s in targets.items():
    print(f"string rva {rva:#x}: {text_s}")
lea = re.compile(rb"[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]")
for m in lea.finditer(tb):
    tgt = text.VirtualAddress + m.start() + 7 + struct.unpack_from("<i", tb, m.start() + 3)[0]
    if tgt in targets:
        print(f"  lea at rva {text.VirtualAddress + m.start():#x} -> {targets[tgt][:60]}")
