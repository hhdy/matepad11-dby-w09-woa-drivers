"""Build r68: r67 full-PEP0 DSDT + a single ACPI\DBYB0001 battery device.

The battery node carries no _CRS on purpose: dby-batt maps the SPMI arbiter
core (0x0c440000) and observer (0x0e600000) itself, exactly like elishbatt.
A node with no resources still gets a devnode and still starts a driver whose
EvtDevicePrepareHardware ignores the resource list.

Run in WSL:
    python3 build_r68_batt.py
"""

import hashlib
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path("/mnt/d/workbuddy/2026-11-25-22-04-11/native_build")
sys.path.insert(0, str(ROOT / "entry_diag"))
import patch_dsdt_into_boot as pd  # noqa: E402

HERE = ROOT / "dby-batt"
SRC_DSL = ROOT / "dby-pep" / "exp" / "r67-full.dsl"   # 283 KB full-PEP0 baseline
BASE_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r65-wifibus-audio.img"
OUT_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r68-batt.img"

BATT_BLOCK = """        Device (BATT)
        {
            Name (_HID, "DBYB0001")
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

    if any(l.strip() == "Device (BATT)" for l in lines):
        raise SystemExit("BATT already present in source DSDT")

    # insert right after Device (WFBS) so neighbouring nodes stay untouched
    i = next(k for k, l in enumerate(lines) if l.strip() == "Device (WFBS)")
    j = match_brace(lines, i)
    assert lines[j].strip() == "}", lines[j]

    out = lines[:j + 1] + BATT_BLOCK.rstrip("\n").splitlines() + lines[j + 1:]
    dsl = HERE / "r68-batt.dsl"
    dsl.write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"  wrote {dsl.name}: {len(out)} lines")

    r = subprocess.run(["iasl", "-tc", str(dsl)], capture_output=True, text=True)
    log = r.stdout + r.stderr
    if "Compilation successful" not in log:
        print(log[-2500:])
        raise SystemExit("iasl failed")
    m = re.search(r"AML Output (\S+), (\d+) bytes", log)
    aml_path = HERE / "r68-batt.aml"
    base = BASE_IMG.read_bytes()
    aml = aml_path.read_bytes()
    print(f"  AML {len(aml):,} bytes  sha={hashlib.sha256(aml).hexdigest()[:16]}  checksum={sum(aml) % 256}")
    assert sum(aml) % 256 == 0
    assert aml[:4] == b"DSDT"

    img = pd.repack(base, aml)
    OUT_IMG.write_bytes(img)
    print(f"  IMG {OUT_IMG.name}: {len(img):,} bytes  sha256={hashlib.sha256(img).hexdigest()}")
    assert len(img) == len(base), "image size drifted"


if __name__ == "__main__":
    main()
