"""Build r76: r75 (PS_HOLD + landscape270 WinLogo + r70 batt+PEP+ABD DSDT) + ACPI\\DBYS0001 (SNS0)."""

import hashlib
import subprocess
import sys
from pathlib import Path

ROOT = Path("/mnt/d/workbuddy/2026-11-25-22-04-11/native_build")
sys.path.insert(0, str(ROOT / "entry_diag"))
import patch_dsdt_into_boot as pd  # noqa: E402

HERE = ROOT / "dby-sensors"
SRC_DSL = ROOT / "dby-pep" / "r70-batt-pep.dsl"
BASE_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r75-pshold-winlogo-land270-pep.img"
OUT_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r76-sensors.img"

SNS_BLOCK = """        Device (SNS0)
        {
            Name (_HID, "DBYS0001")
            Name (_UID, Zero)
            Method (_STA, 0, NotSerialized)
            {
                Return (0x0F)
            }
        }
"""


def match_brace(lines, start):
    depth = 0
    opened = False
    for j in range(start, len(lines)):
        depth += lines[j].count("{") - lines[j].count("}")
        if "{" in lines[j]:
            opened = True
        if opened and depth == 0:
            return j
    raise RuntimeError("unbalanced braces starting at line %d" % (start + 1))


def main():
    text = SRC_DSL.read_text(encoding="utf-8", errors="replace")
    lines = text.splitlines()

    if any("DBYS0001" in l or l.strip() == "Device (SNS0)" for l in lines):
        raise SystemExit("SNS0 / DBYS0001 already present in source DSDT")

    i = next(k for k, l in enumerate(lines) if l.strip() == "Device (BATT)")
    j = match_brace(lines, i)
    assert lines[j].strip() == "}", lines[j]

    out = lines[:j + 1] + SNS_BLOCK.rstrip("\n").splitlines() + lines[j + 1:]
    dsl = HERE / "r76-sensors.dsl"
    dsl.write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"  wrote {dsl.name}: {len(out)} lines")

    r = subprocess.run(["iasl", "-tc", str(dsl)], capture_output=True, text=True)
    log = r.stdout + r.stderr
    if "Compilation successful" not in log:
        print(log[-2500:])
        raise SystemExit("iasl failed")

    aml_path = HERE / "r76-sensors.aml"
    aml = aml_path.read_bytes()
    print(f"  AML {len(aml):,} bytes  sha={hashlib.sha256(aml).hexdigest()[:16]}  checksum={sum(aml) % 256}")
    assert sum(aml) % 256 == 0
    assert aml[:4] == b"DSDT"

    for marker in (b"DBYS0001", b"DBYB0001", b"DBYA0001", b"DBYP0001", b"DBYT3652", b"DBY6391", b"QCOM2519"):
        assert marker in aml, f"missing marker {marker!r}"
    print("  all 7 ACPI device markers verified in AML!")

    base = BASE_IMG.read_bytes()
    assert len(base) == 10067968, f"unexpected base size {len(base)}"
    img = pd.repack(base, aml)
    OUT_IMG.write_bytes(img)
    sha = hashlib.sha256(img).hexdigest()
    print(f"  IMG {OUT_IMG.name}: {len(img):,} bytes  sha256={sha}")
    assert len(img) == len(base), "image size drifted"


if __name__ == "__main__":
    main()
