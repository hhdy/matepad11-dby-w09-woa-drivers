r"""Build r69: proven r65-wifibus-audio DSDT + Device (BATT) ACPI\DBYB0001 (NO PEP0).

- Keeps r65 audio, Wi-Fi (WFBS), touch, BT, USB, and MADT GIC MSI Frame intact.
- Omits PEP0 (QCOM2519) so its _CRS (0x18220000 RSC, 0x0C300000 AOSS) cannot
  conflict with dby-audio/dby_adsp.
- Adds Device (BATT) _HID "DBYB0001" (no _CRS; dby-batt maps SPMI directly).
"""
import hashlib
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path("/mnt/d/workbuddy/2026-11-25-22-04-11/native_build")
sys.path.insert(0, str(ROOT / "entry_diag"))
import patch_dsdt_into_boot as pd  # noqa: E402

WORK = ROOT / "dby-batt"
SRC_DSL = ROOT / "dby-audio" / "r65-audio.dsl"
BASE_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r65-wifibus-audio.img"
OUT_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r69-batt-nopep.img"

BATT_BLOCK = """
        Device (BATT)
        {
            Name (_HID, "DBYB0001")
            Name (_UID, Zero)
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
"""


def main():
    src = SRC_DSL.read_text(encoding="utf-8")
    assert "Device (BATT)" not in src, "BATT already present"
    assert "QCOM2519" not in src, "Unexpected PEP0 in r65-audio.dsl"
    idx = src.rfind("\n    }\n}")
    assert idx > 0, "Could not locate end of \\_SB scope"

    dsl = WORK / "r69-batt-nopep.dsl"
    aml_path = WORK / "r69-batt-nopep.aml"
    dsl.write_text(src[:idx] + BATT_BLOCK + src[idx:], encoding="utf-8")

    iasl = shutil.which("iasl") or "/tmp/acpica/root/usr/bin/iasl"
    r = subprocess.run([iasl, "-tc", str(dsl)], cwd=str(WORK), capture_output=True, text=True)
    log = r.stdout + r.stderr
    if "Compilation successful" not in log:
        print(log[-2500:])
        raise SystemExit("iasl failed")

    aml = aml_path.read_bytes()
    assert aml[:4] == b"DSDT" and (sum(aml) % 256) == 0
    for marker in (b"DBYA0001", b"DBYB0001", b"DBYP0001", b"DBYT3652", b"DBY6391"):
        assert marker in aml, f"Missing {marker!r} in AML"

    result = pd.repack(BASE_IMG.read_bytes(), aml)
    OUT_IMG.write_bytes(result)
    print(f"AML {len(aml)} B sha256={hashlib.sha256(aml).hexdigest()}")
    print(f"WROTE {OUT_IMG.name}: {len(result)} B sha256={hashlib.sha256(result).hexdigest()}")


if __name__ == "__main__":
    main()
