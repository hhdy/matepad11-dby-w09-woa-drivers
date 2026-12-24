import struct
from capstone import Cs, CS_ARCH_ARM64, CS_MODE_ARM

with open(r'scripts\ntoskrnl.exe', 'rb') as f:
    data = f.read()

e_lfanew = struct.unpack_from('<I', data, 0x3c)[0]
num_sec = struct.unpack_from('<H', data, e_lfanew + 6)[0]
opt_sz = struct.unpack_from('<H', data, e_lfanew + 20)[0]
img_base = struct.unpack_from('<Q', data, e_lfanew + 24 + 24)[0]
sec_off = e_lfanew + 24 + opt_sz

secs = []
for i in range(num_sec):
    o = sec_off + i * 40
    name = data[o:o+8].rstrip(b'\x00').decode('latin1')
    vsize, vaddr, rsize, roff = struct.unpack_from('<IIII', data, o + 8)
    secs.append((name, vaddr, vsize, roff, rsize))

def va_to_off(va):
    rva = va - img_base
    for name, vaddr, vsize, roff, rsize in secs:
        if vaddr <= rva < vaddr + max(vsize, rsize):
            return roff + (rva - vaddr)
    return None

md = Cs(CS_ARCH_ARM64, CS_MODE_ARM)

def disasm(start_va, count=40):
    off = va_to_off(start_va)
    code = data[off:off + count * 4]
    print(f"=== {hex(start_va)} ===")
    for insn in md.disasm(code, start_va):
        print(f"  {hex(insn.address)}: {insn.mnemonic} {insn.op_str}")

disasm(0x1408d14c0, 36)
disasm(0x1402d2460, 32)

# Scan for STR Wt, [Xn, #0x1c0]  -> encoding: 0xb901c000 (mask 0xfffffc00)
# Scan for STR Xt, [Xn, #0x1550] -> encoding: 0xf90aa800 (mask 0xfffffc00)
print("=== STR Wt, [Xn, #0x1c0] in PAGE/text ===")
hits_1c0 = []
hits_1550 = []
for name, vaddr, vsize, roff, rsize in secs:
    if name not in ('.text', 'PAGE', 'INIT'):
        continue
    chunk = data[roff:roff+rsize]
    for i in range(0, len(chunk) - 3, 4):
        w = struct.unpack_from('<I', chunk, i)[0]
        va = img_base + vaddr + i
        if (w & 0xfffffc00) == 0xb901c000:
            hits_1c0.append((name, va))
        if (w & 0xfffffc00) == 0xf90aa800:
            hits_1550.append((name, va))

print(f"Total STR [Xn, #0x1c0] hits: {len(hits_1c0)}")
for name, va in hits_1c0:
    if 0x1408d0000 <= va <= 0x140910000 or 0x1402c0000 <= va <= 0x140300000 or 0x1406e0000 <= va <= 0x140720000:
        print(f"  [PPM-range] {name} {hex(va)}")

print(f"Total STR [Xn, #0x1550] hits: {len(hits_1550)}")
for name, va in hits_1550:
    print(f"  {name} {hex(va)}")
