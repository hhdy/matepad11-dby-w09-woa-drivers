import subprocess, sys

nt = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
ranges = [
    ('PpmQueryMaxFreq 0x1406f8550', 0x1406f8550, 0x1406f8600),
    ('0x1406f99a0', 0x1406f99a0, 0x1406f9a40),
    ('0x140709d10', 0x140709d10, 0x140709da0),
    ('0x140709fa0', 0x140709fa0, 0x14070a030),
    ('0x1402d20d0', 0x1402d20d0, 0x1402d2160),
    ('0x1406fcba0 (STR [xN,#0x150])', 0x1406fcb60, 0x1406fcc00),
]
for label, s, e in ranges:
    print(f'=== {label} ===')
    out = subprocess.check_output(['llvm-objdump', '-d', f'--start-address={hex(s)}', f'--stop-address={hex(e)}', nt], text=True)
    for line in out.splitlines():
        if line.startswith('140'):
            print(line)
