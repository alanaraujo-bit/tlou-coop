"""Find vtables of a class from a string its methods reference.

usage: vtfind.py <exe> "<string>"
  1. locate the string in the image
  2. find RIP-relative LEA instructions that reference it
  3. take the enclosing function (start = after the preceding int3/ret padding)
  4. list .rdata slots holding that function's address (vtable entries) and the vtable start
"""
import re
import struct
import sys

import pefile

exe, needle = sys.argv[1], sys.argv[2].encode()
pe = pefile.PE(exe, fast_load=True)
base = pe.OPTIONAL_HEADER.ImageBase
data = pe.__data__
sec = {s.Name.rstrip(b"\0").decode(): s for s in pe.sections}
text, rdata = sec[".text"], sec[".rdata"]


def rva_of(off):
    return pe.get_rva_from_offset(off)


hits = [m.start() for m in re.finditer(re.escape(needle + b"\0"), data)]
str_rvas = []
for off in hits:
    # require a string start (preceded by NUL)
    if data[off - 1] == 0:
        str_rvas.append(rva_of(off))
print("string rvas:", [hex(r) for r in str_rvas])

t0 = text.PointerToRawData
tbytes = data[t0:t0 + text.SizeOfRawData]
lea = re.compile(rb"[\x48\x4c]\x8d[\x05\x0d\x15\x1d\x25\x2d\x35\x3d]", re.S)
funcs = set()
for m in lea.finditer(tbytes):
    i = m.start()
    disp = struct.unpack_from("<i", tbytes, i + 3)[0]
    ins_rva = text.VirtualAddress + i
    target = ins_rva + 7 + disp
    if target in str_rvas:
        # walk back to padding: function starts follow CC bytes on 16-byte boundaries
        j = i
        while j > 0 and not (tbytes[j - 1] == 0xCC and (text.VirtualAddress + j) % 16 == 0):
            j -= 1
        funcs.add(text.VirtualAddress + j)
        print(f"lea at rva {ins_rva:#x} -> func {text.VirtualAddress + j:#x}")

r0 = rdata.PointerToRawData
rbytes = data[r0:r0 + rdata.SizeOfRawData]
for f in sorted(funcs):
    q = struct.pack("<Q", base + f)
    for m in re.finditer(re.escape(q), rbytes):
        slot = rdata.VirtualAddress + m.start()
        # vtable start: walk back while previous qwords look like code pointers into .text
        k = m.start()
        while k >= 8:
            v = struct.unpack_from("<Q", rbytes, k - 8)[0] - base
            if text.VirtualAddress <= v < text.VirtualAddress + text.Misc_VirtualSize:
                k -= 8
            else:
                break
        print(f"func {f:#x} in vtable slot rva {slot:#x} (index {(m.start() - k) // 8}), vtable starts rva {rdata.VirtualAddress + k:#x}")
