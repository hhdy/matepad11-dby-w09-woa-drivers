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

# Find ALL LDR Wt, [Xn, #0x1c0] and STR Wt, [Xn, #0x1c0] in Ppm* region or all sections
# Also check where 0x1550 is referenced (mov xN, #0x1550 -> 0xd282aa00, mask 0xffffffe0; or add xN, xM, #0x1550)
# Wait: 0x1550 = 0x1000 + 0x550; in add immediate shifted: 0x91400400 (add #0x1000) then add #0x550!
# Better: check LDR/STR [Xn, #0x1550]:
# LDR Xt, [Xn, #0x1550] = 0xf94aa800 (mask 0xfffffc00)
# STR Xt, [Xn, #0x1550] = 0xf90aa800 (mask 0xfffffc00)
# Also check Prcb->PowerState is at +0x1400! So PerfDomain = [PowerState + #0x150]!
# STR Xt, [Xn, #0x150] = 0xf900a800 (mask 0xfffffc00)
hits_str_1c0 = []
hits_ldr_1550 = []
hits_str_150_ppm = []
for name, srva, sraw, srsz in secs:
    if name not in ('.text', 'PAGE', 'INIT', 'PAGELK'):
        continue
    chunk = data[sraw:sraw + srsz]
    for off in range(0, srsz, 4):
        w = struct.unpack_from('<I', chunk, off)[0]
        va = imgbase + srva + off
        if (w & 0xfffffc00) == 0xb901c000:
            hits_str_1c0.append((name, va))
        if (w & 0xfffffc00) == 0xf94aa800:
            hits_ldr_1550.append((name, va))
        if (w & 0xfffffc00) == 0xf900a800:
            if 0x1406f0000 <= va <= 0x140710000 or 0x1408d0000 <= va <= 0x1408f0000 or 0x1402c0000 <= va <= 0x1402f0000:
                hits_str_150_ppm.append((name, va))

print(f'=== ALL STR Wt, [Xn, #0x1c0] ({len(hits_str_1c0)}) ===')
for n, va in hits_str_1c0:
    print(f'  {n}: 0x{va:x}')

print(f'=== ALL LDR Xt, [Xn, #0x1550] ({len(hits_ldr_1550)}) ===')
for n, va in hits_ldr_1550:
    print(f'  {n}: 0x{va:x}')

print(f'=== STR Xt, [Xn, #0x150] in PPM ranges ({len(hits_str_150_ppm)}) ===')
for n, va in hits_str_150_ppm:
    print(f'  {n}: 0x{va:x}')
