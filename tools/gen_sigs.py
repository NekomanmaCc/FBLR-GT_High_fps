"""Generate byte signatures (with wildcards) for every location the mod depends on.

Usage:  python3 tools/gen_sigs.py path/to/Main.exe [src/fblr_sigs.h]
Needs:  pip install pefile capstone

For each item an anchor instruction in the current Main.exe is given. Starting at the
anchor, whole instructions are added until the masked pattern occurs exactly once in
.text. Masked (wildcard) bytes: rel32 of call/jmp/jcc and any 32-bit displacement or
immediate that points into the image (absolute addresses of code/data), because those
change when the game is rebuilt. Struct offsets and constants stay literal.

Output: sigs.h (C table) + a self-test (random-fill every wildcard byte, search again).
"""
import sys, random, struct
import pefile, capstone

if len(sys.argv) < 2:
    sys.exit(__doc__)
EXE = sys.argv[1]
OUT = sys.argv[2] if len(sys.argv) > 2 else 'src/fblr_sigs.h'
p = pefile.PE(EXE); IB = p.OPTIONAL_HEADER.ImageBase
text = next(s for s in p.sections if s.Characteristics & 0x20)
tva = IB + text.VirtualAddress; tdata = text.get_data()[:text.Misc_VirtualSize]
md = capstone.Cs(capstone.CS_ARCH_X86, capstone.CS_MODE_32)
md.detail = True
IMG_LO, IMG_HI = 0x400000, 0x1000000
MIN_LIT = 14
TEXT = bytearray(tdata)

# Anchors are VAs in the 2020-08 Steam build (SHA-1 4D98DAAB5FBAB71E8ABFFF493AFF6C52037ECA57).
# To support another build, find the same instructions there and update the anchors.
# name, anchor VA, extract offsets (label, byte offset from anchor of an imm32 the mod reads)
ITEMS = [
    # core
    ("PUSH_FRAMEMOVE",   0x41F76A, [("fn", 1)]),
    ("PUSH_FRAMERENDER", 0x41F7CE, [("fn", 1)]),
    ("MTX_COPY",         0x42FD50, []),
    ("MTX_MUL",          0x463370, []),
    ("CAM_UPDATE",       0x430260, []),
    ("REF_CAMERA",       0x4312A9, [("g", 2)]),
    ("REF_FPSMGR",       0x465CB4, [("g", 1)]),
    # render-state replay
    ("REF_DRAWMGR",      0x452A64, [("g", 2)]),
    ("CHK_DRAWMGR_3A0",  0x430EB4, []),
    ("REF_POSTFX",       0x4313EF, [("g", 2)]),
    ("CHK_POSTFX_28",    0x453BB3, []),
    ("REF_REFL",         0x430440, [("g", 2)]),
    ("CHK_REFL_2EC",     0x4618E7, []),
    ("CHK_REFL_2F0",     0x4618DB, []),
    ("CHK_REFL_DEREF",   0x461C0E, []),
    ("REF_2DQ",          0x431995, [("g", 2)]),
    ("CHK_2DQ_4E4C",     0x4358EB, []),
    ("CHK_2DQ_4E48",     0x435B84, []),
    ("REF_GLARE",        0x4313DE, [("g", 2)]),
    ("CHK_GLARE_2C8",    0x455E02, []),
    ("CHK_GLARE_434",    0x455AE3, []),
    ("CHK_GLARE_438",    0x455B04, []),
    ("REF_POSTOBJ",      0x4313D0, [("g", 1)]),
    ("CHK_POSTOBJ_520",  0x456FA7, []),
    # text queue / shadow hooks
    ("TEXTQ_DRAW",       0x44CAC0, []),
    ("CHK_TEXTQ_14C",    0x44CB45, []),
    ("SHADOW_LIGHT",     0x452A60, []),
    # fullscreen refresh + borderless
    ("FS_REFRESH",       0x41D316, []),
    ("WND_STORE",        0x4BCA07, [("g", 2)]),
    ("REF_DISPMODE",     0x41E65B, [("g", 2)]),
    ("REF_SETTINGS",     0x41F603, [("g", 2)]),
]

def insn_at(va):
    return next(md.disasm(bytes(TEXT[va - tva: va - tva + 16]), va))

def mask_for(ins):
    m = [True] * ins.size          # True = literal
    def wild(off, n):
        for k in range(off, off + n): m[k] = False
    b = ins.bytes
    if ins.mnemonic in ('call', 'jmp') or ins.mnemonic.startswith('j'):
        if ins.size >= 5 and (b[0] in (0xE8, 0xE9) or (b[0] == 0x0F and 0x80 <= b[1] <= 0x8F)):
            wild(ins.size - 4, 4)
            return m
    if ins.disp_size == 4:
        v = struct.unpack_from('<I', b, ins.disp_offset)[0]
        if IMG_LO <= v < IMG_HI: wild(ins.disp_offset, 4)
    if ins.imm_size == 4 and ins.imm_offset:
        v = struct.unpack_from('<I', b, ins.imm_offset)[0]
        if IMG_LO <= v < IMG_HI: wild(ins.imm_offset, 4)
    return m

def find_all(pat, msk, text):
    # anchor on the longest literal run
    best, bs, run, rs = 0, 0, 0, 0
    for i, lit in enumerate(msk + [False]):
        if lit:
            if run == 0: rs = i
            run += 1
        else:
            if run > best: best, bs = run, rs
            run = 0
    key = bytes(pat[bs:bs + best])
    out = []; i = text.find(key)
    while i != -1:
        st = i - bs
        if st >= 0 and st + len(pat) <= len(text) and all((not msk[k]) or text[st + k] == pat[k] for k in range(len(pat))):
            out.append(st)
        i = text.find(key, i + 1)
    return out

def build(name, anchor):
    pat, msk = [], []
    va = anchor
    while len(pat) < 96:
        ins = insn_at(va)
        pat += list(ins.bytes); msk += mask_for(ins); va += ins.size
        if sum(msk) < 6: continue
        hits = find_all(pat, msk, TEXT)
        if len(hits) == 1:
            assert hits[0] + tva == anchor, name
            # margin: keep adding instructions until >= MIN_LIT literal bytes,
            # without running into int3 padding / the next function
            while sum(msk) < MIN_LIT and len(pat) < 64:
                nxt = insn_at(va)
                if nxt.bytes[0] == 0xCC or nxt.mnemonic == 'ret': break
                pat += list(nxt.bytes); msk += mask_for(nxt); va += nxt.size
                if nxt.mnemonic in ('jmp',): break
            assert find_all(pat, msk, TEXT) == [anchor - tva], name
            return pat, msk
    raise SystemExit(f"{name}: no unique pattern within 96 bytes")

sigs = []
for name, anchor, ex in ITEMS:
    pat, msk = build(name, anchor)
    for lbl, off in ex: assert not msk[off] and not msk[off + 3], (name, 'extract offset must be a wildcard')
    sigs.append((name, anchor, pat, msk, ex))
    s = ' '.join(f'{b:02x}' if l else '??' for b, l in zip(pat, msk))
    print(f'{name:18s} {anchor:#x} len={len(pat):2d}  {s}')

# ---- self test: randomise every wildcard byte of every match in a copy of .text
rnd = random.Random(1)
T2 = bytearray(TEXT)
for name, anchor, pat, msk, ex in sigs:
    st = anchor - tva
    for k, lit in enumerate(msk):
        if not lit: T2[st + k] = rnd.randrange(256)
for name, anchor, pat, msk, ex in sigs:
    hits = find_all(pat, msk, T2)
    assert hits == [anchor - tva], (name, hits)
print("self-test: all", len(sigs), "signatures still unique after randomising wildcard bytes")

# ---- emit C
with open(OUT, 'w') as f:
    f.write('/* Generated by gen_sigs.py from Main.exe (Steam build, SHA-1 4D98DAAB...). Do not edit by hand.\n'
            ' * "??" = wildcard (absolute address / rel32 that moves when the game is rebuilt). */\n')
    f.write('enum {\n' + ''.join(f'    SIG_{n},\n' for n, *_ in sigs) + '    SIG_COUNT\n};\n')
    f.write('static const struct { const char* name; uintptr_t knownVA; const char* pat; } kSigs[SIG_COUNT] = {\n')
    for name, anchor, pat, msk, ex in sigs:
        s = ' '.join(f'{b:02x}' if l else '??' for b, l in zip(pat, msk))
        f.write(f'    {{ "{name}", 0x{anchor:08X}, "{s}" }},\n')
    f.write('};\n')
print("wrote", OUT)
