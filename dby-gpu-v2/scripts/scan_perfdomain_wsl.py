import struct, subprocess

path = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
with open(path, 'rb') as f:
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

# STR Wt, [Xn, #0x1c0]: imm12 = 0x1c0/4 = 0x70 -> (0x70 << 10) = 0x1c000 -> 0xb901c000
# STR Xt, [Xn, #0x1550]: imm12 = 0x1550/8 = 0x2aa -> (0x2aa << 10) = 0xaa800 -> 0xf90aa800
# Also check STR Wt, [Xn, #0x54] (PerfState->CurrentMhz): imm12 = 0x15 -> 0xb9005400
hits_1c0, hits_1550 = [], []
for name, srva, sraw, srsz in secs:
    if name not in ('.text', 'PAGE', 'INIT', 'PAGELK'):
        continue
    chunk = data[sraw:sraw + srsz]
    for off in range(0, srsz, 4):
        w = struct.unpack_from('<I', chunk, off)[0]
        va = imgbase + srva + off
        if (w & 0xfffffc00) == 0xb901c000:
            hits_1c0.append((name, va))
        elif (w & 0xfffffc00) == 0xf90aa800:
            hits_1550.append((name, va))

print(f'=== STR Wt, [Xn, #0x1c0] total={len(hits_1c0)} ===')
for n, va in hits_1c0:
    if 0x1402c0000 <= va <= 0x140310000 or 0x1406e0000 <= va <= 0x140720000 or 0x1408c0000 <= va <= 0x140910000:
        print(f'  {n}: 0x{va:x}')

print(f'=== STR Xt, [Xn, #0x1550] total={len(hits_1550)} ===')
for n, va in hits_1550:
    print(f'  {n}: 0x{va:x}')
