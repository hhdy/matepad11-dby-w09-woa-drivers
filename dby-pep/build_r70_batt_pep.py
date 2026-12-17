"""Build r70: r68-batt full-PEP0 DSDT with ABD._DEP removed so qcabd enumerates independently.

- Keeps r65 audio (DBYA0001), Wi-Fi (WFBS/DBYP0001/DBY6391), touch (DBYT3652), BT,
  battery (DBYB0001), and full PEP0 (QCOM2519 + PEPH) verbatim.
- Removes Name (_DEP, Package (One) { \\_SB.PEP0 }) from Device (ABD) (QCOM2527)
  so ABD enumerates and registers ROP1 without waiting on PEP0.

Run in WSL:
    python3 /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-pep/build_r70_batt_pep.py
"""
import hashlib
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path("/mnt/d/workbuddy/2026-11-25-22-04-11/native_build")
sys.path.insert(0, str(ROOT / "entry_diag"))
import patch_dsdt_into_boot as pd  # noqa: E402

SRC_DSL = ROOT / "dby-batt" / "r68-batt.dsl"
BASE_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r65-wifibus-audio.img"
OUT_DIR = ROOT / "dby-pep"
OUT_DSL = OUT_DIR / "r70-batt-pep.dsl"
OUT_AML = OUT_DIR / "r70-batt-pep.aml"
OUT_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r70-batt-pep.img"

OLD_ABD_DEP = """        Device (ABD)
        {
            Name (_DEP, Package (One)  // _DEP: Dependencies
            {
                \\_SB.PEP0
            })
            Name (_HID, "QCOM2527")  // _HID: Hardware ID"""

NEW_ABD_NODEP = """        Device (ABD)
        {
            Name (_HID, "QCOM2527")  // _HID: Hardware ID"""


def main():
    text = SRC_DSL.read_text(encoding="utf-8", errors="replace")
    assert text.count(OLD_ABD_DEP) == 1, f"Expected 1 ABD._DEP block, found {text.count(OLD_ABD_DEP)}"
    patched = text.replace(OLD_ABD_DEP, NEW_ABD_NODEP, 1)
    OUT_DSL.write_text(patched, encoding="utf-8")
    print(f"Wrote {OUT_DSL.name} ({len(patched):,} bytes)")

    iasl = shutil.which("iasl") or "/tmp/acpica/root/usr/bin/iasl"
    r = subprocess.run([iasl, "-tc", str(OUT_DSL)], cwd=str(OUT_DIR), capture_output=True, text=True)
    log = r.stdout + r.stderr
    if "Compilation successful" not in log:
        print(log[-2500:])
        raise SystemExit("iasl failed")

    aml = OUT_AML.read_bytes()
    assert aml[:4] == b"DSDT", "Bad DSDT signature"
    assert sum(aml) % 256 == 0, "Bad DSDT checksum"
    for marker in (b"DBYA0001", b"DBYB0001", b"DBYP0001", b"DBYT3652", b"DBY6391", b"QCOM2519", b"QCOM2527", b"PEPH"):
        assert marker in aml, f"Missing marker {marker!r} in AML"
    print(f"AML {len(aml):,} B  sha256={hashlib.sha256(aml).hexdigest()}")

    base = BASE_IMG.read_bytes()
    img = pd.repack(base, aml)
    assert len(img) == len(base), f"Image size drift: {len(img)} != {len(base)}"
    OUT_IMG.write_bytes(img)
    print(f"IMG {OUT_IMG.name}: {len(img):,} B  sha256={hashlib.sha256(img).hexdigest()}")


if __name__ == "__main__":
    main()
