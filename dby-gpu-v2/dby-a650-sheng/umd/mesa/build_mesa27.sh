#!/usr/bin/env bash
set -euo pipefail

# Reproducible, isolated Mesa 27 Turnip / Native Freedreno WGL / Zink WGL build for DBY A650.
# This script never writes the source checkout, ref trees, or old build trees.
# Run inside WSL as root with one job only.

ROOT=${ROOT:-/root/mesa-build/sheng-mesa}
DBY=${DBY:-/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng}
REF=${REF:-/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/ref/Adreno740-UMD-Mesa}
SHA=3b45ed48e81f5237e66199add1d4aaa25150e270
ARCH=${ARCH:-all}
MODE=${MODE:-turnip}
JOBS=${JOBS:-1}

die() { echo "build_mesa27: $*" >&2; exit 2; }
[[ "$JOBS" == 1 ]] || die "JOBS must be 1"
command -v meson >/dev/null || die "meson is required"
command -v ninja >/dev/null || die "ninja is required"
[[ -f "$REF/apply_turnip_27.py" ]] || die "missing reference overlay"
[[ -f "$REF/freedreno-native-ogl27.patch" ]] || die "missing WGL overlay"

mkdir -p "$ROOT" "$DBY/out/umd/mesa"
tarball="$ROOT/mesa-$SHA.tar.gz"
src="$ROOT/mesa-$SHA"
if [[ ! -d "$src" ]]; then
  curl -fLsS --retry 2 "https://gitlab.freedesktop.org/mesa/mesa/-/archive/$SHA/mesa-$SHA.tar.gz" -o "$tarball"
  echo "9d6fd39841a610c7687d94acca8e252d86438051f10530e8608f3d2487a3dc58  $tarball" | sha256sum -c -
  got=$(gzip -dc "$tarball" | { git get-tar-commit-id; cat >/dev/null; })
  [[ "$got" == "$SHA" ]] || die "Mesa archive commit is $got, expected $SHA"
  tar xzf "$tarball" -C "$ROOT"
fi

prepare_common() {
  local tree="$ROOT/src-common"
  [[ ! -e "$tree" ]] || die "incomplete preparation: $tree"
  cp -a "$src" "$tree"
  mkdir -p "$tree/src/freedreno/drm"
  cp -a "$REF/overlay/src/freedreno/drm/wddm" "$tree/src/freedreno/drm/"
  python3 "$REF/apply_turnip_27.py" "$tree"
  python3 "$DBY/umd/mesa/patch_dby_wddm_3gap.py" "$tree"
  printf '%s\n' "$tree"
}

write_cross() {
  local arch="$1" out="$2"
  local cc cpu family windres
  case "$arch" in
    arm64) cc=aarch64-w64-mingw32; cpu=aarch64; family=aarch64; windres=aarch64-w64-mingw32-windres ;;
    x64) cc=x86_64-w64-mingw32; cpu=x86_64; family=x86_64; windres=x86_64-w64-mingw32-windres ;;
    x86) cc=i686-w64-mingw32; cpu=i686; family=x86; windres=i686-w64-mingw32-windres ;;
    *) die "unknown architecture $arch" ;;
  esac
  cat > "$out" <<EOF
[binaries]
c = '/opt/llvm-mingw/bin/${cc}-clang'
cpp = '/opt/llvm-mingw/bin/${cc}-clang++'
ar = '/opt/llvm-mingw/bin/llvm-ar'
strip = '/opt/llvm-mingw/bin/llvm-strip'
windres = '/opt/llvm-mingw/bin/${windres}'
[built-in options]
c_link_args = ['-static', '-static-libgcc']
cpp_link_args = ['-static', '-static-libgcc', '-static-libstdc++']
[host_machine]
system = 'windows'
cpu_family = '${family}'
cpu = '${cpu}'
endian = 'little'
EOF
}

build_arch() {
  local arch="$1"
  local suffix="" cpu=aarch64
  case "$arch" in
    arm64) suffix=""; cpu=aarch64 ;;
    x64) suffix="_x64"; cpu=x86_64 ;;
    x86) suffix="_x86"; cpu=i686 ;;
    *) die "unknown architecture $arch" ;;
  esac

  local tree="$ROOT/src-$arch" build="$ROOT/build-$arch" cross="$ROOT/$arch-mingw.ini"
  local gallium_drv="" vulkan_drv="" opengl_opt="false" wgl_name="adreno740_ogl"

  if [[ "$MODE" == wgl ]]; then
    tree="$ROOT/src-dby-wgl-$arch"
    build="$ROOT/build-dby-wgl-$arch"
    gallium_drv="freedreno"
    vulkan_drv=""
    opengl_opt="true"
    wgl_name="dby_ogl_freedreno${suffix}"
    if [[ ! -d "$tree" ]]; then
      [[ ! -e /tmp/mesa27-fd ]] || die "/tmp/mesa27-fd already in use"
      cp -a "$ROOT/src-common" /tmp/mesa27-fd
      local ref_ogl=adreno740_ogl_freedreno
      if [[ "$arch" == x86 ]]; then ref_ogl=adreno740_ogl_freedreno_x86; fi
      python3 "$REF/apply_freedreno_ogl.py" /tmp/mesa27-fd "$ref_ogl"
      python3 - /tmp/mesa27-fd "$wgl_name" "$suffix" <<'PY'
import pathlib, sys
root, wgl_name, suffix = pathlib.Path(sys.argv[1]), sys.argv[2], sys.argv[3]
rc = root / "src/gallium/targets/wgl/adreno740_ogl.rc"
s = rc.read_text(encoding="utf-8")
for old in ("adreno740_ogl_freedreno_x86.dll", "adreno740_ogl_freedreno.dll"):
    s = s.replace(old, f"{wgl_name}.dll")
s = s.replace("Adreno 740", "Adreno 650")
rc.write_text(s, encoding="utf-8")

fb = root / "src/gallium/targets/wgl/freedreno_dxgi_framebuffer.cpp"
fs = fb.read_text(encoding="utf-8")
old_blk = (
    '      const wchar_t *name = sizeof(void *) == 4 ? L"adreno740_d3d11umd_x86.dll"\n'
    '                                                : L"adreno740_d3d11umd.dll";'
)
new_blk = f'      const wchar_t *name = L"dby_d3d11umd{suffix}.dll";'
if fs.count(old_blk) == 1:
    fs = fs.replace(old_blk, new_blk, 1)
elif fs.count(new_blk) != 1:
    raise SystemExit("Unexpected freedreno_dxgi_framebuffer.cpp WSI loader block")
fb.write_text(fs, encoding="utf-8")
PY
      mv /tmp/mesa27-fd "$tree"
    fi
  elif [[ "$MODE" == zink ]]; then
    tree="$ROOT/src-dby-zink-$arch"
    build="$ROOT/build-dby-zink-$arch"
    gallium_drv="zink"
    vulkan_drv=""
    opengl_opt="true"
    wgl_name="dby_ogl_zink${suffix}"
    if [[ ! -d "$tree" ]]; then
      cp -a "$ROOT/src-common" "$tree"
      python3 - "$tree" "$wgl_name" <<'PY'
import pathlib, sys
root, wgl_name = pathlib.Path(sys.argv[1]), sys.argv[2]
zs = root / "src/gallium/drivers/zink/zink_screen.c"
s = zs.read_text(encoding="utf-8")
old = (
    '#if defined(_M_IX86) || defined(__i386__)\n'
    '   const char *icd_name = "vulkan_freedreno_x86.dll";\n'
    '#else\n'
    '   const char *icd_name = "vulkan_freedreno.dll";\n'
    '#endif'
)
new = (
    '#if defined(_M_IX86) || defined(__i386__)\n'
    '   const char *icd_name = "vulkan_freedreno_x86.dll";\n'
    '#elif defined(__x86_64__) || defined(_M_AMD64)\n'
    '   const char *icd_name = "vulkan_freedreno_x64.dll";\n'
    '#else\n'
    '   const char *icd_name = "vulkan_freedreno.dll";\n'
    '#endif'
)
if s.count(old) == 1:
    zs.write_text(s.replace(old, new, 1), encoding="utf-8")
elif s.count(new) != 1:
    raise SystemExit("Unexpected zink_screen.c ICD block")

rc = root / "src/gallium/targets/wgl/adreno740_ogl.rc"
rs = rc.read_text(encoding="utf-8")
rs = rs.replace("adreno740_ogl.dll", f"{wgl_name}.dll").replace("Adreno 740", "Adreno 650")
rc.write_text(rs, encoding="utf-8")
PY
    fi
  elif [[ "$MODE" == turnip ]]; then
    gallium_drv=""
    vulkan_drv="freedreno"
    opengl_opt="false"
    [[ -d "$tree" ]] || cp -a "$ROOT/src-common" "$tree"
    python3 "$DBY/umd/mesa/patch_dby_wddm_3gap.py" "$tree"
    python3 - "$tree/src/vulkan/wsi/wsi_common_win32.cpp" "$suffix" <<'PY'
import pathlib, sys
p = pathlib.Path(sys.argv[1])
s = p.read_text()
old = '? "adreno740_d3d11umd_x86.dll" : "adreno740_d3d11umd.dll"'
new = '? "dby_d3d11umd_x86.dll" : "dby_d3d11umd%s.dll"' % sys.argv[2]
if s.count(old) == 1:
    p.write_text(s.replace(old, new))
elif s.count(new) != 1:
    raise SystemExit("Unexpected WSI loader")
PY
  else
    die "invalid MODE=$MODE"
  fi

  if [[ ! -f "$build/build.ninja" ]]; then
    write_cross "$arch" "$cross"
    meson setup "$build" "$tree" --cross-file "$cross" \
      -Dbuildtype=release -Dplatforms=windows -Dshader-cache=enabled \
      -Dgallium-drivers="$gallium_drv" \
      -Dvulkan-drivers="$vulkan_drv" \
      -Dopengl="$opengl_opt" \
      -Dgles1=disabled -Dgles2=disabled -Degl=disabled -Dglx=disabled \
      -Dllvm=disabled -Dzstd=disabled -Dzlib=enabled -Dfreedreno-kmds=msm \
      -Dc_args=-I/root/mesa-build/wdk-inc -Dcpp_args=-I/root/mesa-build/wdk-inc \
      -Dgallium-wgl-dll-name="$wgl_name" \
      -Dzlib:default_library=static
  fi

  local dest="$DBY/out/umd/mesa/$arch"
  mkdir -p "$dest"
  if [[ "$MODE" == turnip ]]; then
    local vk=src/freedreno/vulkan name="vulkan_freedreno$suffix"
    local icd="$vk/freedreno_icd.$cpu.json"
    ninja -C "$build" -j1 "$vk/vulkan_freedreno.dll" "$icd"
    python3 - "$build/$vk/vulkan_freedreno.dll" "$build/$icd" "$dest" "$name" "$suffix" <<'PY'
from pathlib import Path
import json, sys, shutil
dll, icd, dest = map(Path, sys.argv[1:4])
name, suffix = sys.argv[4:]
if ('dby_d3d11umd' + suffix + '.dll').encode() not in dll.read_bytes():
    raise SystemExit('Missing DBY WSI binding')
doc = json.loads(icd.read_text())
doc['ICD']['library_path'] = './' + name + '.dll'
shutil.copyfile(dll, dest / (name + '.dll'))
(dest / (name + '_icd.json')).write_text(json.dumps(doc, indent=2) + chr(10))
PY
    /opt/llvm-mingw/bin/llvm-readobj --file-headers --coff-imports --coff-exports "$dest/$name.dll" > "$dest/$name.readobj.txt"
  else
    ninja -C "$build" -j1 "src/gallium/targets/wgl/${wgl_name}.dll"
    cp -f "$build/src/gallium/targets/wgl/${wgl_name}.dll" "$dest/${wgl_name}.dll"
    /opt/llvm-mingw/bin/llvm-readobj --file-headers --coff-imports --coff-exports "$dest/${wgl_name}.dll" > "$dest/${wgl_name}.readobj.txt"
  fi
  find "$dest" -type f ! -name MANIFEST.txt -printf '%f\n' | sort > "$dest/MANIFEST.txt"
}

if [[ ! -f "$ROOT/.prepared-$SHA" ]]; then
  prepare_common >/dev/null
  touch "$ROOT/.prepared-$SHA"
else
  python3 "$DBY/umd/mesa/patch_dby_wddm_3gap.py" "$ROOT/src-common"
fi

case "$ARCH" in
  all) for a in arm64 x64 x86; do build_arch "$a"; done ;;
  arm64|x64|x86) build_arch "$ARCH" ;;
  dry-run) echo "Mesa=$SHA architectures=arm64,x64,x86 mode=$MODE jobs=1 output=$DBY/out/umd/mesa" ;;
  *) die "ARCH must be all, arm64, x64, x86, or dry-run" ;;
esac
