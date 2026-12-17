"""Build Mu-dby_w09.r64-wifibus.img from Mu-dby_w09.r63-ipin.img:
  1. Replace DSDT: remove QPPX/R0RR/PCI0 (eliminating pci.sys Code 12 root port),
     add standalone Device (WFBS) _HID "DBYPCIE" owning Bus0+Bus1 ECAM 0x60000000 (2 MB).
  2. Append standard ACPI 6.0 GIC MSI Frame (Type 0x0D, 24 bytes) to APIC (MADT):
     Base=0x17A10000 (GICD_SETSPI_NSR=+0x40=0x17A10040), Flags=1, SPICount=32, SPIBase=0x0320.
"""
import hashlib
import lzma
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path('/mnt/d/workbuddy/2026-11-25-22-04-11/native_build')
sys.path.insert(0, str(ROOT / 'kep-guard-stage'))
sys.path.insert(0, str(ROOT / 'entry_diag'))
import make_uefi_landscape as land  # noqa: E402
import patch_dsdt_into_boot as pd   # noqa: E402

WORK = ROOT / 'dby-wifibus'
DSL_IN = ROOT / 'entry_diag' / 'r61.dsl'
DSL_OUT = WORK / 'r64-wifibus.dsl'
AML_OUT = WORK / 'r64-wifibus.aml'
BASE_IMG = ROOT / 'entry_diag' / 'Mu-dby_w09.r63-ipin.img'
OUT_IMG = ROOT / 'entry_diag' / 'Mu-dby_w09.r64-wifibus.img'

src = DSL_IN.read_text(encoding='utf-8')
start_cut = src.index('        /* r58: stub power resource')
end_cut = src.rfind('\n    }\n}')
assert 0 < start_cut < end_cut

wfbs = """        Device (WFBS)
        {
            Name (_HID, "DBYP0001")
            Name (_UID, Zero)
            Name (_CCA, Zero)
            Name (_S0W, Zero)
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
            Name (_CRS, ResourceTemplate ()
            {
                Memory32Fixed (ReadWrite,
                    0x60000000,         // PCIe0 Bus 0 DBI + Bus 1 ECAM (2 MB)
                    0x00200000,
                    )
            })
        }
"""
DSL_OUT.write_text(src[:start_cut] + wfbs + src[end_cut:], encoding='utf-8')
subprocess.run(['iasl', '-tc', str(DSL_OUT)], cwd=str(WORK), check=True)

new_dsdt = AML_OUT.read_bytes()
assert new_dsdt[:4] == b'DSDT' and (sum(new_dsdt) % 256) == 0

# ACPI 6.0 GIC MSI Frame (Type 0x0D, 24 B):
# PhysBase=0x17A10000 (+0x40 = 0x17A10040 GICD_SETSPI_NSR), Flags=1 (SPIBase/Count override),
# SPICount=32, SPIBase=0x0320 (800 = GIC SPI 0x300 + 32)
msi_frame = struct.pack('<BBHIQIHH', 0x0D, 24, 0, 0, 0x17A10000, 1, 32, 0x0320)
assert len(msi_frame) == 24


def patch_madt(orig_apic: bytes) -> bytes:
    assert orig_apic[:4] == b'APIC'
    assert struct.unpack_from('<I', orig_apic, 4)[0] == len(orig_apic)
    new_apic = bytearray(orig_apic + msi_frame)
    struct.pack_into('<I', new_apic, 4, len(new_apic))
    new_apic[9] = 0
    new_apic[9] = (-sum(new_apic)) & 0xFF
    assert sum(new_apic) % 256 == 0
    return bytes(new_apic)


base = BASE_IMG.read_bytes()
end = land.NATIVE_FD + land.FD_BYTES
outer = land.Volume(base[land.NATIVE_FD:end])
inner = land.unpack_guided(outer)
acpi_before = inner.files[pd.ACPI]

entries = pd.acpi_sections(acpi_before)
sections = []
new_apic_saved = None
for index, (kind, blob) in enumerate(entries):
    if blob[:4] == b'DSDT':
        blob = new_dsdt
    elif blob[:4] == b'APIC':
        blob = patch_madt(blob)
        new_apic_saved = blob
    section = (4 + len(blob)).to_bytes(3, 'little') + bytes([kind]) + blob
    if index != len(entries) - 1:
        section += b'\x00' * ((-len(section)) % 4)
    sections.append(section)

assert new_apic_saved is not None
new_acpi_ffs = pd.with_body(acpi_before, b''.join(sections))
target = inner.replace({pd.ACPI: new_acpi_ffs}, grow=True)

original = outer.files[land.FV_IMAGE]
header = original.body[24:37]
props = header[0]
payload = (b'\x04\x00\x00\x19' + (len(target.data) + 4).to_bytes(3, 'little')
           + b'\x17' + target.data)
filters = [{'id': lzma.FILTER_LZMA1, 'dict_size': land.uint(header, 1),
            'lc': props % 9, 'lp': (props // 9) % 5, 'pb': props // 45}]
packed = lzma.compress(payload, format=lzma.FORMAT_ALONE, filters=filters)
assert packed[:5] == header[:5]
packed = packed[:5] + len(payload).to_bytes(8, 'little') + packed[13:]
body = (len(packed) + 24).to_bytes(3, 'little') + original.body[3:24] + packed
new_outer = outer.replace({land.FV_IMAGE: pd.with_body(original, body)})

result = bytearray(base)
result[land.NATIVE_FD:end] = new_outer.data
result[576:596] = land.boot_id(result)

# Full readback verification
rb_outer = land.Volume(bytes(result[land.NATIVE_FD:end]))
rb_inner = land.unpack_guided(rb_outer)
assert rb_inner.data == target.data
for kind, blob in pd.acpi_sections(rb_inner.files[pd.ACPI]):
    if blob[:4] == b'DSDT':
        assert blob == new_dsdt
        print(f'Verified DSDT: {len(blob)} B, cksum={sum(blob)%256}')
    elif blob[:4] == b'APIC':
        assert blob == new_apic_saved
        print(f'Verified APIC: {len(blob)} B, cksum={sum(blob)%256}, msi_frame={blob[-24:].hex()}')

OUT_IMG.write_bytes(result)
print(f'WROTE {OUT_IMG.name}: {len(result)} B, SHA256={hashlib.sha256(result).hexdigest()}')
