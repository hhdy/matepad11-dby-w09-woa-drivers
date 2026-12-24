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

# STR Wt, [Xn, #0x54]: 0xb9005400 (mask 0xfffffc00)
# Check in PPM ranges
ppm = [(0x1402c8000, 0x1402e0000), (0x140515000, 0x140538000), (0x1406f5000, 0x140715000)]
for name, srva, sraw, srsz in secs:
    if name not in ('.text', 'PAGE'): continue
    for off in range(0, srsz, 4):
        va = imgbase + srva + off
        if not any(a <= va <= b for a, b in ppm): continue
        w = struct.unpack_from('<I', data, sraw + off)[0]
        if (w & 0xfffffc00) == 0xb9005400:
            print(f'STR #0x54: {name} 0x{va:x}')
            out = subprocess.check_output(['llvm-objdump', '-d', f'--start-address={hex(va-16)}', f'--stop-address={hex(va+12)}', nt], text=True)
            for l in out.splitlines():
                if l.startswith('140'): print('  ' + l)
