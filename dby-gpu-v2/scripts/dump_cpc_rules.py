import struct
with open('/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/fxppm.sys','rb') as f:
    data = f.read()
pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe+6)[0]
opthdr = struct.unpack_from('<H', data, pe+20)[0]
sec_off = pe + 24 + opthdr
secs = []
for i in range(nsec):
    name = data[sec_off+i*40:sec_off+i*40+8].rstrip(b'\0').decode()
    vsz, rva, rsz, raw = struct.unpack_from('<IIII', data, sec_off+i*40+8)
    secs.append((name, rva, raw, rsz))
def va2off(va):
    rva = va - 0x140000000
    for name, srva, sraw, srsz in secs:
        if srva <= rva < srva + srsz:
            return sraw + (rva - srva)
    return None
print('--- strings at 0x140038108..0x140038318 ---')
o0 = va2off(0x140038100)
raw_block = data[o0:o0+0x220]
i = 0
while i < len(raw_block):
    if 0x20 <= raw_block[i] < 0x7f:
        j = raw_block.find(b'\0', i)
        if j > i + 3:
            print(f'0x{0x140038100+i:x}: {raw_block[i:j].decode()}')
            i = j + 1
            continue
    i += 1
print('--- literal pool 0x140020d08..0x140020d64 ---')
for va in range(0x140020d08, 0x140020d68, 4):
    o = va2off(va)
    val = struct.unpack_from('<I', data, o)[0]
    print(f'0x{va:x}: 0x{val:08x} (b0={val&0xff}, b1={(val>>8)&0xff}, off={(val>>16)&0xffff:#x})')
