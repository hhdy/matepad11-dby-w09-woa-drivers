import subprocess

nt = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
addrs = [
    0x1402d7b20, 0x14052c814, 0x1405366f4, 0x140536d60,
    0x1406f57e4, 0x1406fcc1c, 0x1406fce40, 0x14070056c,
    0x140700664, 0x14070b3b8, 0x1408e9450
]
for a in addrs:
    out = subprocess.check_output(['llvm-objdump', '-d', f'--start-address={hex(a-8)}', f'--stop-address={hex(a+24)}', nt], text=True)
    lines = [l for l in out.splitlines() if l.startswith('140')]
    print(f'=== {hex(a)} ===')
    for l in lines:
        print('  ' + l)
