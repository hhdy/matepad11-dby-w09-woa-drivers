"""Build Mu-dby_w09.r66-pep.img = r65 (WiFi+audio) baseline + Qualcomm PEP (QCOM2519).

Ported from lgs3137/windows_oem_xiaomi_elish (Platform/Drivers/01_elish-pep, qcpep8250.inf):
  * Device(ABD)  _HID QCOM2527, OperationRegion(ROP1, GenericSerialBus) — the ONLY
    static dependency of PEP0 (Field(\\_SB.ABD.ROP1)). Also Alias(\\_SB.PSUB,_SUB).
  * Device(PEP0) _HID QCOM2519, _CID PNP0D80; _CRS = 5 IRQs + RSC/AOP MSGRAM windows;
    power-domain PPPP(0x39)/PRRP(0x1B) packages.
  * THTZ (thermal) and NPUR (needs \\_SB.AGR0) methods TRIMMED — DBY has no thermal-zone
    tree and no AGR0, so those bodies would evaluate against non-existent objects.

Cross-checked against DBY's own live FDT (Mu-dby_w09.r65.../dtb.dtb):
  * RSC: rsc@18200000 reg = <0x18200000 0x10000 x3>, interrupts SPI 3/4/5 -> GSI 0x23/0x24/0x25.
    PEP0 _CRS RSC window 0x18220000/0x10000 == drv-2 window; IRQ 0x25 == drv-2 (SPI 5). VERIFIED.
  * AOP: qcom,qmp-aop@c300000 reg = <0xc300000 0x1000> == 0x0C300000/0x400 + 0x0C300400/0xC00. VERIFIED.
  * IRQs 0x21A/0x21B/0x21C/0x21D/0x265: NO independent DBY evidence (AOP uses mailbox, not SMP2P).
    Kept verbatim to match elish resource layout; TOGGLE_DROP_UNVERIFIED_IRQ switches to safe set.

Everything else in r65 (WFBS WiFi bus, AUD0 audio, DBBT bt, TP01 touch, USB0 PNP0D15,
SYSM ACPI0010/ACPI0007 CPU containers with _LPI) is preserved byte-for-byte.
"""
import subprocess
import sys
from pathlib import Path

ROOT = Path('/mnt/d/workbuddy/2026-11-25-22-04-11/native_build')
sys.path.insert(0, str(ROOT / 'entry_diag'))
import patch_dsdt_into_boot as pd  # noqa: E402

WORK = ROOT / 'dby-pep'
DSL_R65 = ROOT / 'dby-audio' / 'r65-audio.dsl'
PEP_ONLY = ROOT / 'entry_diag' / 'elish-merge-r1' / 'candidate' / 'dby-usb-pep-only-r1.dsl'
DSL_OUT = WORK / 'r66-pep.dsl'
AML_OUT = WORK / 'r66-pep.aml'
BASE_IMG = ROOT / 'entry_diag' / 'Mu-dby_w09.r65-wifibus-audio.img'
OUT_IMG = ROOT / 'entry_diag' / 'Mu-dby_w09.r66-pep.img'

TOGGLE_DROP_UNVERIFIED_IRQ = False  # True -> drop 0x21A..0x21D + 0x265 from PEP0._CRS

r65 = DSL_R65.read_text(encoding='utf-8')
pep = PEP_ONLY.read_text(encoding='utf-8')

# --- extract PPID/_BID + ABD + PEP0 block from the validated pep-only candidate --
a = pep.index('        /* ---- support methods required by PEP0._SUB')
b = pep.rfind('\n    }\n}')          # just past PEP0's closing brace
block = pep[a:b].rstrip() + '\n'
assert 'Device (ABD)' in block and 'Device (PEP0)' in block
assert 'Method (THTZ' not in block and 'Method (NPUR' not in block

if TOGGLE_DROP_UNVERIFIED_IRQ:
    for irq in ('0x0000021A', '0x0000021B', '0x0000021C', '0x0000021D', '0x00000265'):
        tpl = f'                    Interrupt (ResourceConsumer, Level, ActiveHigh, ExclusiveAndWake, ,, )\n                    {{\n                        {irq},\n                    }}\n'
        block = block.replace(tpl, '')
        tpl2 = f'                    Interrupt (ResourceConsumer, Edge, ActiveHigh, Exclusive, ,, )\n                    {{\n                        {irq},\n                    }}\n'
        block = block.replace(tpl2, '')
        tpl3 = f'                    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive, ,, )\n                    {{\n                        {irq},\n                    }}\n'
        block = block.replace(tpl3, '')

# --- inject before Scope(_SB) closing brace -------------------------------------
anchor = r65.rfind('\n    }\n}')
assert anchor > 0
merged = r65[:anchor] + '\n' + block + r65[anchor:]

# namespace safety: every external ref PEP0 needs must already exist in r65
for obj in ('Name (PSUB', 'Name (SOID', 'Name (PLST', 'Name (DPP0', 'Name (DPP1',
            'Name (MPP0', 'Name (MPP1'):
    assert obj in merged, obj

DSL_OUT.write_text(merged, encoding='utf-8')
subprocess.run(['iasl', '-tc', str(DSL_OUT)], cwd=str(WORK), check=True)

# --- verify AML ----------------------------------------------------------------
new_dsdt = AML_OUT.read_bytes()
assert new_dsdt[:4] == b'DSDT'
assert (sum(new_dsdt) % 256) == 0, 'DSDT checksum invalid'

txt = new_dsdt  # crude signature probe on raw AML
for needle in (b'QCOM2519', b'QCOM2527', b'PNP0D80', b'DBYP0001', b'DBYA0001',
               b'DBY6391', b'DBYT3652', b'ACPI0010', b'ACPI0007'):
    assert needle in txt, needle

# --- repack into boot image ----------------------------------------------------
result = pd.repack(BASE_IMG.read_bytes(), new_dsdt)
OUT_IMG.write_bytes(result)

import hashlib
print('DSL :', DSL_OUT, len(merged), 'bytes')
print('AML :', len(new_dsdt), 'bytes  sha256', hashlib.sha256(new_dsdt).hexdigest())
print('IMG :', OUT_IMG, len(result), 'bytes')
print('IMG sha256', hashlib.sha256(result).hexdigest())
print('PEP0 present, ABD present, r65 devices preserved')
