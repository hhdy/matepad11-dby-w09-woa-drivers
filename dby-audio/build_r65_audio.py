"""Build Mu-dby_w09.r65-wifibus-audio.img from proven Mu-dby_w09.r64-wifibus.img:
  - Preserves WFBS (ACPI\\DBYP0001), TP01, DBBT, USB0, and MADT GIC MSI Frame byte-for-byte.
  - Adds Device (AUD0) _HID "DBYA0001" for dby-audio.sys (PortCls WaveRT quad speaker + mic).
"""
import hashlib
import subprocess
import sys
from pathlib import Path

ROOT = Path('/mnt/d/workbuddy/2026-11-25-22-04-11/native_build')
sys.path.insert(0, str(ROOT / 'entry_diag'))
import patch_dsdt_into_boot as pd  # noqa: E402

WORK = ROOT / 'dby-audio'
DSL_IN = ROOT / 'dby-wifibus' / 'r64-wifibus.dsl'
DSL_OUT = WORK / 'r65-audio.dsl'
AML_OUT = WORK / 'r65-audio.aml'
BASE_IMG = ROOT / 'entry_diag' / 'Mu-dby_w09.r64-wifibus.img'
OUT_IMG = ROOT / 'entry_diag' / 'Mu-dby_w09.r65-wifibus-audio.img'

src = DSL_IN.read_text(encoding='utf-8')
idx = src.rfind('\n    }\n}')
assert idx > 0

aud0 = """
        Device (AUD0)
        {
            Name (_HID, "DBYA0001")
            Name (_UID, Zero)
            Name (_CCA, Zero)
            Name (_S0W, Zero)
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
"""
DSL_OUT.write_text(src[:idx] + aud0 + src[idx:], encoding='utf-8')
subprocess.run(['iasl', '-tc', str(DSL_OUT)], cwd=str(WORK), check=True)

new_dsdt = AML_OUT.read_bytes()
assert new_dsdt[:4] == b'DSDT' and (sum(new_dsdt) % 256) == 0

result = pd.repack(BASE_IMG.read_bytes(), new_dsdt)
OUT_IMG.write_bytes(result)
print(f'WROTE {OUT_IMG.name}: {len(result)} B, SHA256={hashlib.sha256(result).hexdigest()}')
