import struct, subprocess
p = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
with open(p, 'rb') as f:
    data = f.read()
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

# Scan INIT section for ADRP + ADD targeting 0x140b99b30 (page 0x140b99000, off 0xb30)
target = 0x140b99b30
target_page = target & ~0xfff
target_off = target & 0xfff
for name, srva, sraw, srsz in secs:
    if name not in ('.text', 'PAGE', 'INIT'): continue
    for off in range(0, srsz - 8, 4):
        insn = struct.unpack_from('<I', data, sraw + off)[0]
        # ADRP: op=1 (bit31), bits 28..24 = 10000
        if (insn & 0x9f000000) == 0x90000000:
            pc = imgbase + srva + off
            immlo = (insn >> 29) & 3
            immhi = (insn >> 5) & 0x7ffff
            imm = (immhi << 2) | immlo
            if imm & (1 << 20): imm -= (1 << 21)
            page = (pc & ~0xfff) + (imm << 12)
            if page == target_page:
                # check next 6 insns for ADD with #0xb30
                for k in range(1, 7):
                    i2 = struct.unpack_from('<I', data, sraw + off + k*4)[0]
                    if (i2 & 0xffc00000) == 0x91000000:
                        imm12 = (i2 >> 10) & 0xfff
                        if imm12 == target_off:
                            print(f'REF ~MHz in {name} at 0x{pc:x}')
