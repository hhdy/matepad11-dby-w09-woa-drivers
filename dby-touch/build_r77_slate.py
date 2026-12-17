"""Build r77-slate: r76-sensors + ACPI\PNP0C60 (CONV) for native Windows 11 ConvertibleSlateMode injection."""

import hashlib
import subprocess
import sys
from pathlib import Path

ROOT = Path("/mnt/d/workbuddy/2026-11-25-22-04-11/native_build")
sys.path.insert(0, str(ROOT / "entry_diag"))
import patch_dsdt_into_boot as pd  # noqa: E402

HERE = ROOT / "dby-touch"
SRC_DSL = ROOT / "dby-sensors" / "r76-sensors.dsl"
BASE_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r76-sensors.img"
OUT_IMG = ROOT / "entry_diag" / "Mu-dby_w09.r77-slate.img"

CONV_BLOCK = """        Device (CONV)
        {
            Name (_HID, "DBYC0060")
            Name (_CID, "PNP0C60")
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

    if any("PNP0C60" in l or l.strip() == "Device (CONV)" for l in lines):
        raise SystemExit("CONV / PNP0C60 already present in source DSDT")

    i = next(k for k, l in enumerate(lines) if l.strip() == "Device (SNS0)")
    j = match_brace(lines, i)
    assert lines[j].strip() == "}", lines[j]

    out = lines[:j + 1] + CONV_BLOCK.rstrip("\n").splitlines() + lines[j + 1:]
    dsl = HERE / "r77-slate.dsl"
    dsl.write_text("\n".join(out) + "\n", encoding="utf-8")
    print(f"  wrote {dsl.name}: {len(out)} lines")

    r = subprocess.run(["iasl", "-tc", str(dsl)], capture_output=True, text=True)
    log = r.stdout + r.stderr
    if "Compilation successful" not in log:
        print(log[-2500:])
        raise SystemExit("iasl failed")

    aml_path = HERE / "r77-slate.aml"
    aml = aml_path.read_bytes()
    print(f"  AML {len(aml):,} bytes  sha={hashlib.sha256(aml).hexdigest()[:16]}  checksum={sum(aml) % 256}")
    assert sum(aml) % 256 == 0
    assert aml[:4] == b"DSDT"

    for marker in (b"DBYC0060", b"PNP0C60", b"DBYS0001", b"DBYB0001", b"DBYA0001", b"DBYP0001", b"DBYT3652", b"DBY6391", b"QCOM2519"):
        assert marker in aml, f"missing marker {marker!r}"
    print("  all 9 ACPI device markers verified in AML!")

    base = BASE_IMG.read_bytes()
    assert len(base) == 10067968, f"unexpected base size {len(base)}"
    base_sha = hashlib.sha256(base).hexdigest()
    assert base_sha == "82cd89f96c028cebd4c6d28ced03b3f280fbc93df9d8b5a9090f7e405c2abaca", f"unexpected base sha {base_sha}"
    img = pd.repack(base, aml)
    OUT_IMG.write_bytes(img)
    sha = hashlib.sha256(img).hexdigest()
    print(f"  IMG {OUT_IMG.name}: {len(img):,} bytes  sha256={sha}")
    assert len(img) == len(base), "image size drifted"


if __name__ == "__main__":
    main()
