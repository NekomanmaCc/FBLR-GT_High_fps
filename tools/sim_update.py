"""Usage: python3 tools/sim_update.py path/to/Main.exe Main_fake_update.exe

Make a fake 'updated' Main.exe: insert INS bytes into .text at CUT (code after it
moves by INS), move .data by DDELTA, and rewrite every rel32 branch and every absolute
address operand accordingly (linear-sweep disassembly)."""
import sys, struct
import pefile, capstone
if len(sys.argv) < 3:
    sys.exit(__doc__)
p = pefile.PE(sys.argv[1]); IB = p.OPTIONAL_HEADER.ImageBase
d = open(sys.argv[1], 'rb').read()
text = p.sections[0]; tva = IB + text.VirtualAddress; tdata = text.get_data()
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True
CUT, INS, DDELTA = 0x440000, 0x1230, 0x2000
TEXT_LO, TEXT_HI = tva, tva + len(tdata)
data_sec = [s for s in p.sections if s.Name.startswith(b'.data')][0]
D_LO = IB + data_sec.VirtualAddress; D_HI = D_LO + data_sec.Misc_VirtualSize
def mapva(v):
    if TEXT_LO <= v < TEXT_HI and v >= CUT: return v + INS
    if D_LO <= v < D_HI: return v + DDELTA
    return v
t = bytearray(tdata)
fix = 0; off = 0
while off < len(t):
    chunk = bytes(t[off:off+16]); va = tva + off
    try: ins = next(md.disasm(chunk, va))
    except StopIteration: off += 1; continue
    b = ins.bytes
    if (b[0] in (0xE8, 0xE9) and ins.size == 5) or (b[0] == 0x0F and 0x80 <= b[1] <= 0x8F and ins.size == 6):
        rel = struct.unpack_from('<i', b, ins.size - 4)[0]
        tgt = va + ins.size + rel
        nva, ntg = mapva(va), mapva(tgt)
        nrel = ntg - (nva + ins.size)
        if -2**31 <= nrel < 2**31 and TEXT_LO <= tgt < TEXT_HI:
            struct.pack_into('<i', t, off + ins.size - 4, nrel); fix += 1
    else:
        for o, sz in ((ins.disp_offset, ins.disp_size), (ins.imm_offset, ins.imm_size)):
            if sz == 4 and o and o + 4 <= len(b):
                v = struct.unpack_from('<I', b, o)[0]
                nv = mapva(v)
                if nv != v: struct.pack_into('<I', t, off + o, nv); fix += 1
    off += ins.size
cut = CUT - tva
newt = t[:cut] + b'\xcc' * INS + t[cut:len(t) - INS]
d2 = bytearray(d)
ts = p.sections[0].PointerToRawData
d2[ts:ts + len(newt)] = newt
# move .data: shift its VirtualAddress (contents identical)
so = p.sections[2].get_file_offset()
struct.pack_into('<I', d2, so + 12, data_sec.VirtualAddress + DDELTA)
open(sys.argv[2], 'wb').write(d2)
print('fixups', fix)
