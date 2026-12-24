import struct, subprocess
p = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/ntoskrnl.exe'
# Check if fxppm.sys or qcpep has ~MHz, and disassemble NtPowerInformation
for fn in ['fxppm.sys']:
    fp = '/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/scripts/' + fn
    d = open(fp,'rb').read()
    print(fn, '~MHz in file:', '~MHz'.encode('utf-16le') in d)
# Find NtPowerInformation in ntoskrnl.exe exports or KiServiceTable
with open(p,'rb') as f: data = f.read()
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
def rva2off(rva):
    for name, srva, sraw, srsz in secs:
        if srva <= rva < srva + srsz:
            return sraw + (rva - srva)
    return None
exp_rva = struct.unpack_from('<I', data, pe+24+112)[0]
eo = rva2off(exp_rva)
num_names = struct.unpack_from('<I', data, eo+24)[0]
funcs_rva = struct.unpack_from('<I', data, eo+28)[0]
names_rva = struct.unpack_from('<I', data, eo+32)[0]
ords_rva = struct.unpack_from('<I', data, eo+36)[0]
for i in range(num_names):
    nrva = struct.unpack_from('<I', data, rva2off(names_rva)+i*4)[0]
    no = rva2off(nrva)
    s = data[no:no+60].split(b'\0')[0].decode(errors='ignore')
    if s in ('NtPowerInformation', 'PoCallDriver', 'KeQueryMaximumProcessorCountEx') or 'PowerInformation' in s:
        ordv = struct.unpack_from('<H', data, rva2off(ords_rva)+i*2)[0]
        frva = struct.unpack_from('<I', data, rva2off(funcs_rva)+ordv*4)[0]
        print(f'Export {s}: 0x{imgbase+frva:x}')
