import struct, subprocess

nt = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
addrs = [
    0x1402a21e8, 0x14035a224, 0x14035e55c, 0x14035eb64, 0x140391e18,
    0x1404be4e8, 0x1404f6ac4, 0x1404f6bec, 0x1405e9ae4, 0x1406569a8,
    0x14065e274, 0x14067afe0, 0x1406b9e54, 0x1406b9fcc, 0x1406ba044,
    0x1406be3f4, 0x1406bf134, 0x140762268, 0x14077a9e8, 0x14077b938,
    0x1407f8f40, 0x14085a01c, 0x140889ebc, 0x14088c4d0, 0x14088e9ac,
    0x14088fc10, 0x140976fd0, 0x14097a758, 0x14097a984, 0x14097adfc,
    0x14097ae94, 0x1409a3fac, 0x140a83de8, 0x140aac050, 0x140ab9c18,
    0x140aba000, 0x140b209c0, 0x140b3ca08, 0x140b58f24, 0x140b6d834,
]
# Filter to ones whose nearest preceding export starts with Po/Ke/Hal/Ki/Ppm
for a in addrs:
    out = subprocess.check_output(['llvm-objdump', '-d', f'--start-address={hex(a-8)}', f'--stop-address={hex(a+12)}', nt], text=True)
    lines = [l for l in out.splitlines() if l.strip()]
    sym = [l for l in lines if '<' in l and '>:' in l]
    sym_s = sym[0] if sym else ''
    if any(k in sym_s for k in ('Po', 'Ke', 'Hal', 'Ki', 'Ppm', 'NtPower')):
        print(f'*** {hex(a)} {sym_s}')
        for l in lines:
            if l.startswith('140'): print('  ' + l)
