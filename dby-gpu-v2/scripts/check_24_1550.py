import subprocess

nt = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
# Check all 18 .text hits of LDR Xt, [Xn, #0x1550]
addrs = [
    0x1402be8fc, 0x1402d117c, 0x1402d177c, 0x1402d20ec, 0x1402d2408,
    0x1402d246c, 0x1402d350c, 0x1402d3b00, 0x1402d3d10, 0x1402da91c,
    0x1402db500, 0x1402ded10, 0x140519580, 0x14051975c, 0x1405220c8,
    0x140522b08, 0x14052ba7c, 0x140533e54,
]
for a in addrs:
    out = subprocess.check_output(['llvm-objdump', '-d', f'--start-address={hex(a)}', f'--stop-address={hex(a+0x40)}', nt], text=True)
    lines = [l for l in out.splitlines() if l.startswith('140')]
    hits = [l for l in lines if 'str' in l or '#0x1c0' in l or '#0x774' in l or '#0x54' in l]
    if hits:
        print(f'=== {hex(a)} ===')
        for l in lines[:12]:
            print('  ' + l)
