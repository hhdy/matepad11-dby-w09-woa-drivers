import struct, subprocess

nt = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
with open(nt, 'rb') as f:
    data = f.read()

pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe + 6)[0]
opthdr = struct.unpack_from('<H', data, pe + 20)[0]
imgbase = struct.unpack_from('<Q', data, pe + 24 + 24)[0]
sec_off = pe + 24 + opthdr
secs = []
for i in range(nsec):
    name = data[sec_off + i * 40:sec_off + i * 40 + 8].rstrip(b'\0').decode(errors='ignore')
    vsz, rva, rsz, raw = struct.unpack_from('<IIII', data, sec_off + i * 40 + 8)
    secs.append((name, rva, raw, rsz))

ppm_ranges = [(0x1402c0000, 0x1402f0000), (0x140510000, 0x140540000), (0x1406f0000, 0x140720000), (0x1408c8000, 0x1408f0000)]
def in_ppm(va):
    return any(a <= va <= b for a, b in ppm_ranges)

# Check 64-bit STR [Xn, #0x1c0] = 0xf900e000 (mask 0xfffffc00)
# Check 64-bit STP [Xn, #0x1c0] (imm7 = 0x38): 0xa9000000 | (0x38 << 15) = 0xa91c0000 (mask 0xffc00000 -> wait imm7 is bits 21:15)
# Check 64-bit STP [Xn, #0x1b8] (imm7 = 0x37): 0xa91b8000 (mask 0xffc00000? no, bits 31:22 = 0xa90>>2, bits 21:15 = imm7 -> mask 0xffff8000)
# Also check ALL writes to [PowerState + #0x150] (PerfDomain):
# 64-bit STR [Xn, #0x150] = 0xf900a800 (mask 0xfffffc00)
# 64-bit STP [Xn, #0x150] (imm7 = 0x2a): 0xa9150000 (mask 0xffff8000)
# 64-bit STP [Xn, #0x148] (imm7 = 0x29): 0xa9148000 (mask 0xffff8000)
for name, srva, sraw, srsz in secs:
    if name not in ('.text', 'PAGE', 'INIT'): continue
    for off in range(0, srsz, 4):
        va = imgbase + srva + off
        if not in_ppm(va): continue
        w = struct.unpack_from('<I', data, sraw + off)[0]
        if (w & 0xfffffc00) == 0xf900e000:
            print(f'STR64 #0x1c0: {name} 0x{va:x}')
        elif (w & 0xffff8000) in (0xa91c0000, 0xa91b8000):
            print(f'STP64 #0x1b8/1c0: {name} 0x{va:x}')
        elif (w & 0xffff8000) in (0xa9150000, 0xa9148000):
            print(f'STP64 #0x148/150: {name} 0x{va:x}')
        elif (w & 0xfffffc00) == 0xf900a800:
            print(f'STR64 #0x150: {name} 0x{va:x}')
