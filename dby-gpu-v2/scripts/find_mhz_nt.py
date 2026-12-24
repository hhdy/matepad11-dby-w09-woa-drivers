import struct, subprocess
p = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
with open(p, 'rb') as f:
    data = f.read()
pe = struct.unpack_from('<I', data, 0x3c)[0]
nsec = struct.unpack_from('<H', data, pe+6)[0]
opthdr = struct.unpack_from('<H', data, pe+20)[0]
imgbase = struct.unpack_from('<Q', data, pe+24+24)[0]
sec_off = pe + 24 + opthdr
secs = []
for i in range(nsec):
    name = data[sec_off+i*40:sec_off+i*40+8].rstrip(b'\0').decode(errors='ignore')
    vsz, rva, rsz, raw = struct.unpack_from('<IIII', data, sec_off+i*40+8)
    secs.append((name, rva, raw, rsz))
def off2va(off):
    for name, srva, sraw, srsz in secs:
        if sraw <= off < sraw + srsz:
            return imgbase + srva + (off - sraw), name
    return None, None
needle = '~MHz'.encode('utf-16le')
pos = 0
while True:
    idx = data.find(needle, pos)
    if idx == -1: break
    va, name = off2va(idx)
    print(f'Found ~MHz at file 0x{idx:x} VA 0x{va:x} sec {name}')
    pos = idx + 2
# Also find NtPowerInformation export
exp_rva = struct.unpack_from('<I', data, pe+24+112)[0]
def rva2off(rva):
    for name, srva, sraw, srsz in secs:
        if srva <= rva < srva + srsz:
            return sraw + (rva - srva)
    return None
eo = rva2off(exp_rva)
num_names = struct.unpack_from('<I', data, eo+24)[0]
funcs_rva = struct.unpack_from('<I', data, eo+28)[0]
names_rva = struct.unpack_from('<I', data, eo+32)[0]
ords_rva = struct.unpack_from('<I', data, eo+36)[0]
for i in range(num_names):
    nrva = struct.unpack_from('<I', data, rva2off(names_rva)+i*4)[0]
    no = rva2off(nrva)
    s = data[no:no+60].split(b'\0')[0].decode(errors='ignore')
    if 'PowerInformation' in s or 'ProcessorPower' in s:
        ordv = struct.unpack_from('<H', data, rva2off(ords_rva)+i*2)[0]
        frva = struct.unpack_from('<I', data, rva2off(funcs_rva)+ordv*4)[0]
        print(f'Export {s}: 0x{imgbase+frva:x}')
