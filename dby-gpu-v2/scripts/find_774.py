import struct
def scan_774(path):
    with open(path, 'rb') as f: data = f.read()
    pe = struct.unpack_from('<I', data, 0x3c)[0]
    nsec = struct.unpack_from('<H', data, pe+6)[0]
    opthdr = struct.unpack_from('<H', data, pe+20)[0]
    imgbase = struct.unpack_from('<Q', data, pe+24+24)[0]
    sec_off = pe + 24 + opthdr
    secs = []
    for i in range(nsec):
        name = data[sec_off+i*40:sec_off+i*40+8].rstrip(b'\0').decode(errors='ignore')
        vsz, rva, rsz, raw = struct.unpack_from('<IIII', data, sec_off+i*40+8)
        secs.append((name, rva, raw, rsz))
    # STR Wt, [Xn, #0x774] => imm12 = 0x774/4 = 0x1dd. Encoding: 10 111 0 01 00 imm12 Rn Rt => top10=0x2e4 (0xb9000000)
    # LDR Wt, [Xn, #0x774] => top10=0x2e5 (0xb9400000)
    writes, reads = [], []
    for name, srva, sraw, srsz in secs:
        if name not in ('.text', 'PAGE', 'INIT', 'PAGELK'): continue
        for off in range(0, srsz, 4):
            insn = struct.unpack_from('<I', data, sraw + off)[0]
            if (insn & 0xffc00000) == 0xb9000000 and ((insn >> 10) & 0xfff) == 0x1dd:
                writes.append((name, imgbase + srva + off))
            elif (insn & 0xffc00000) == 0xb9400000 and ((insn >> 10) & 0xfff) == 0x1dd:
                reads.append((name, imgbase + srva + off))
    print(f'=== {path}: STR [Xn,#0x774] ({len(writes)}) ===')
    for n, va in writes[:30]: print(f'  {n}: 0x{va:x}')
    print(f'=== {path}: LDR [Xn,#0x774] ({len(reads)}) ===')
    for n, va in reads[:30]: print(f'  {n}: 0x{va:x}')

scan_774('/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe')
