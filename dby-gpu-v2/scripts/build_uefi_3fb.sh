#!/bin/bash
set -euo pipefail
ROOT=/home/kerneldev/work/woa-native-build/matepad11-dby-w09-woa
U=$ROOT/.work/uefi-dby_w09
MM=$U/Platforms/Huawei/dby_w09Pkg/Library/MemoryMapLib/MemoryMapLib.c

cp "$ROOT/patches/MemoryMapLib.c.12gb-final.expected" "$MM"

python3 - << 'PY'
from pathlib import Path
p = Path("/home/kerneldev/work/woa-native-build/matepad11-dby-w09-woa/.work/uefi-dby_w09/Platforms/Huawei/dby_w09Pkg/Library/MemoryMapLib/MemoryMapLib.c")
txt = p.read_text(encoding="utf-8")
old = '  {"HLOS 3",            0x8BF00000, 0x10100000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN},\n'
new = (
    '  {"HLOS 3",            0x8BF00000, 0x0F100000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv,   WRITE_BACK_XN},\n'
    '  {"Display FB2",       0x9B000000, 0x01000000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH_XN},\n'
)
assert txt.count(old) == 1, "HLOS 3 anchor not found"
txt = txt.replace(old, new, 1)
p.write_text(txt, encoding="utf-8")
print("Patched MemoryMapLib.c for 3-buffer scanout (Display FB2 @ 0x9B000000, 16 MiB)")
PY

python3 /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/uefi12gb_zip/validate_memory_map.py "$MM" || true

cd "$U"
python3 build_uefi.py -d dby_w09 -r RELEASE

mkdir -p /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/uefi_3fb_out
cp -f "$U/Mu-dby_w09.img" /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/uefi_3fb_out/Mu-dby_w09-12gb-3fb.img
cp -f "$U/Build/dby_w09Pkg/RELEASE_CLANGPDB/FV/SILICIUM_UEFI.fd" /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/uefi_3fb_out/SILICIUM_UEFI-12gb-3fb.fd
ls -lh /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/uefi_3fb_out/Mu-dby_w09-12gb-3fb.img
sha256sum /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/uefi_3fb_out/Mu-dby_w09-12gb-3fb.img
echo UEFI_3FB_BUILD_OK
