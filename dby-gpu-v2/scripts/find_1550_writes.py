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

# Search for mov xN, #0x1550 (0xd282aa00, mask 0xffffffe0) across ALL executable sections
print('=== MOV Xd, #0x1550 ===')
for name, srva, sraw, srsz in secs:
    if name not in ('.text', 'PAGE', 'INIT', 'PAGELK'): continue
    for off in range(0, srsz, 4):
        w = struct.unpack_from('<I', data, sraw + off)[0]
        if (w & 0xffffffe0) == 0xd282aa00:
            print(f'  {name}: 0x{imgbase+srva+off:x}')

# Also search for ALL STR Xt, [Xn, #0x1550] or STLR after ADD #0x1550?
# Also check where 0x1406f9154 function stores x19 (PerfDomain) to Prcb!
out = subprocess.check_output(['llvm-objdump', '-d', '--start-address=0x1406f9380', '--stop-address=0x1406f9560', nt], text=True)
print('=== 0x1406f9380..0x1406f9560 (filtered for 1550/1558/150/158/stlr/str x19) ===')
for line in out.splitlines():
    if any(k in line for k in ('1550', '1558', '#0x150', '#0x158', 'stlr', 'str\tx19', 'stp\tx19', 'bl\t')):
        print(line)
