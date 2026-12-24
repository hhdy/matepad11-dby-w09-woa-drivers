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

# Check ALL instructions referencing imm 0x1c0 in PPM regions (0x1402c0000..0x1402f0000, 0x140510000..0x140540000, 0x1406f0000..0x140710000, 0x1408d0000..0x1408f0000)
# 1) ADD Xd, Xn, #0x1c0: (0x91000000 | (0x1c0 << 10)) = 0x91070000, mask 0xfffffc00
# 2) STP Wt1, Wt2, [Xn, #0x1c0]: 0x29000000 | ((0x1c0//4)<<15) -> 0x1c0//4 = 0x70 > 0x3f (out of 7-bit signed range! max STP 32-bit offset is +0xfc)
# 3) LDR Wt, [Xn, #0x1c0]: 0xb941c000, mask 0xfffffc00
# 4) MOV Xd, #0x1c0: 0xd2803800, mask 0xffffffe0
ppm_ranges = [(0x1402c0000, 0x1402f0000), (0x140510000, 0x140540000), (0x1406f0000, 0x140715000), (0x1408c8000, 0x1408f0000)]
def in_ppm(va):
    return any(a <= va <= b for a, b in ppm_ranges)

for name, srva, sraw, srsz in secs:
    if name not in ('.text', 'PAGE', 'INIT'): continue
    for off in range(0, srsz, 4):
        va = imgbase + srva + off
        if not in_ppm(va): continue
        w = struct.unpack_from('<I', data, sraw + off)[0]
        if (w & 0xfffffc00) == 0x91070000:
            print(f'ADD #0x1c0: {name} 0x{va:x}')
        elif (w & 0xfffffc00) == 0xb941c000:
            print(f'LDR #0x1c0: {name} 0x{va:x}')
        elif (w & 0xfffffc00) == 0xb901c000:
            print(f'STR #0x1c0: {name} 0x{va:x}')
        elif (w & 0xffffffe0) == 0xd2803800:
            print(f'MOV #0x1c0: {name} 0x{va:x}')
