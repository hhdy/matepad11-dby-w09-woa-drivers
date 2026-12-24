#!/usr/bin/env python3
"""Build and verify the DBY-W09 standalone WGL dispatcher with LLVM-MinGW."""
import argparse
from pathlib import Path
import subprocess
import tempfile

SOURCE = Path(__file__).resolve().parent
LLVM_BIN = Path("/opt/llvm-mingw/bin")
EXPECTED_EXPORTS = {
    "DrvCopyContext", "DrvCreateContext", "DrvCreateLayerContext",
    "DrvDeleteContext", "DrvDescribeLayerPlane", "DrvDescribePixelFormat",
    "DrvGetLayerPaletteEntries", "DrvGetProcAddress", "DrvPresentBuffers",
    "DrvRealizeLayerPalette", "DrvReleaseContext", "DrvSetCallbackProcs",
    "DrvSetContext", "DrvSetLayerPaletteEntries", "DrvSetPixelFormat",
    "DrvShareLists", "DrvSwapBuffers", "DrvSwapLayerBuffers",
    "DrvValidateVersion",
}


def verify_dispatcher(dll: Path, arch: str):
    readobj = str(LLVM_BIN / "llvm-readobj")
    out = subprocess.check_output(
        [readobj, "--file-headers", "--coff-imports", "--coff-exports", "--coff-load-config", str(dll)],
        text=True,
    )
    exports = set()
    imports = set()
    for line in out.splitlines():
        s = line.strip()
        if s.startswith("Name: Drv"):
            exports.add(s.split("Name: ", 1)[1].strip())
        elif s.startswith("Name: ") and s.lower().endswith(".dll"):
            imports.add(s.split("Name: ", 1)[1].strip().lower())
    if exports != EXPECTED_EXPORTS:
        raise SystemExit(f"{dll.name}: export mismatch: got {len(exports)} ({sorted(exports ^ EXPECTED_EXPORTS)})")
    if imports != {"kernel32.dll", "advapi32.dll"}:
        raise SystemExit(f"{dll.name}: unexpected imports: {sorted(imports)}")
    if arch == "arm64x":
        if "CHPEMetadataPointer:" not in out or "CHPEMetadataPointer: 0x0\n" in out:
            raise SystemExit(f"{dll.name}: missing ARM64X CHPE metadata")
        if "IMAGE_FILE_MACHINE_ARM64" not in out:
            raise SystemExit(f"{dll.name}: wrong machine type for arm64x")
    else:
        if "IMAGE_FILE_MACHINE_I386" not in out:
            raise SystemExit(f"{dll.name}: wrong machine type for x86")
    print(f"[OK] verified {dll} ({arch}, {dll.stat().st_size} bytes, imports={sorted(imports)}, exports=19)")


def build(arch: str, out_root: Path):
    x86 = arch == "x86"
    prefix = str(LLVM_BIN / (("i686" if x86 else "aarch64") + "-w64-mingw32-"))
    out_dir = (out_root / "x86") if x86 else out_root
    dll = out_dir / ("dby_ogl_x86.dll" if x86 else "dby_ogl.dll")
    flags = (["-Wl,--kill-at,--enable-stdcall-fixup,--entry,_DispatchEntry@12"]
             if x86 else ["-marm64x", "-Wl,--entry,DispatchEntry"])
    out_dir.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out_dir) as tmp:
        rc = Path(tmp) / "dispatcher.rc"
        res = rc.with_suffix(".res")
        template = (SOURCE / "dby_ogl_dispatch.rc.in").read_text(encoding="utf-8")
        rc.write_text(template.replace("@ICD_FILENAME@", dll.name), encoding="utf-8")
        subprocess.run([prefix + "windres", "-O", "res", "-i", str(rc), "-o", str(res)], check=True)
        candidate = Path(tmp) / dll.name
        subprocess.run([
            prefix + "clang", *flags, "-std=c11", "-Oz", "-Wall", "-Wextra", "-Wpedantic", "-Werror",
            "-Wframe-larger-than=2047", "-shared", "-nostdlib", "-s", "-Wl,--gc-sections",
            str(SOURCE / "dby_ogl_dispatch.c"), str(SOURCE / "dby_ogl_dispatch.def"),
            str(res), "-ladvapi32", "-lkernel32", "-lmingw32", "-lmingwex", "-o", str(candidate),
        ], check=True)
        verify_dispatcher(candidate, arch)
        candidate.replace(dll)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=("arm64x", "x86", "both"))
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    for target in (("arm64x", "x86") if args.arch == "both" else (args.arch,)):
        build(target, args.output)
