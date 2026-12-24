#!/usr/bin/env bash
set -euo pipefail
export PATH=/opt/llvm-mingw/bin:/usr/local/bin:/usr/bin:/bin
ROOT=/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2
if [[ -z "${DXVK_WORK:-}" ]]; then
  WORK=$(mktemp -d /root/mesa-build/sheng-d3d-XXXXXXXX)
  cp "$ROOT/dby-a650-sheng/umd/d3d/prepare.py" "$WORK/prepare.py"
  (cd "$WORK" && python3 prepare.py)
else
  WORK=$(realpath "$DXVK_WORK")
  [[ "$WORK" == /root/mesa-build/sheng-d3d-* && -s "$WORK/inputs.txt" ]] || exit 2
  cmp "$WORK/prepare.py" "$ROOT/dby-a650-sheng/umd/d3d/prepare.py"
fi
echo "DXVK_WORK=$WORK"
cd "$WORK"
DXVK="$WORK/dxvk-umd"
SRC="$WORK/Adreno740-D3D11-DXVK"
# The reference ABI header uses a relative KMD include. Supply the DBY mainline headers
# in the isolated workspace and add the workspace root to the include search path.
mkdir -p "$WORK/kmd/src"
cp "$ROOT/dby-a650-sheng/src/adreno740_escape.h" "$WORK/kmd/src/adreno740_escape.h"
cp "$ROOT/dby-a650-sheng/src/msm_drm_k.h" "$WORK/kmd/src/msm_drm_k.h"
mkdir -p "$SRC/include/winddk"
cp "$ROOT/umd-dxvk/include/winddk/winddk_compat.h" "$SRC/include/winddk/winddk_compat.h"
WDK=/root/mesa-build/dby-v2/wdk-10.0.26100.0
mkdir -p "$DXVK/build" "$WORK/out"
# Generate a DBY copy of the reference Makefile with the clean DXVK source and names.
cp "$SRC/Makefile" "$WORK/Makefile"
python3 "$ROOT/dby-a650-sheng/umd/d3d/patch_dby_dxvk_video.py" "$SRC/a740_d11_video.cpp"
PATCH="$ROOT/dby-a650-sheng/umd/d3d/dby-dwm-flush.patch"
OUT_D3D="$ROOT/dby-a650-sheng/out/umd/d3d"
if [[ "${DBY_DWM_FLUSH:-0}" == 1 ]]; then
  OUT_D3D="$ROOT/dby-a650-sheng/out/trial-dwm-flush/d3d"
  if ! git -C "$SRC" apply --reverse --check "$PATCH" 2>/dev/null; then
    git -C "$SRC" apply --check "$PATCH"
    git -C "$SRC" apply "$PATCH"
  fi
  # The reference Makefile does not track header dependencies. Rebuild every
  # wrapper object that can see A740D11Device, even in a reused work tree.
  touch "$SRC"/a740_{adapter,device,resource,dxgi,vk_bootstrap}.c "$SRC"/a740_{dxvk,d11_video}.cpp
elif grep -q dbyDwmMpo "$SRC/a740_d11_common.h"; then
  echo 'Use a clean DXVK_WORK for a baseline build' >&2
  exit 2
fi
case "${ARCH:-all}" in
  all) arches=(arm64 x64 x86);;
  arm64|x64|x86) arches=("$ARCH");;
  *) exit 2;;
esac
for arch in "${arches[@]}"; do
  case "$arch" in
    arm64) p=aarch64-w64-mingw32; name=dby_d3d11umd; def=dby_d3d11umd.def; extra=;;
    x64) p=x86_64-w64-mingw32; name=dby_d3d11umd_x64; def=dby_d3d11umd_x64.def; extra=;;
    x86) p=i686-w64-mingw32; name=dby_d3d11umd_x86; def=dby_d3d11umd_x86.def; extra='-Wl,--kill-at';;
  esac
  if [[ "$arch" == x64 ]]; then
    python3 - "$SRC/a740_vk_bootstrap.c" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
s = p.read_text()
old = '#else\n    const char *icd_name = "vulkan_freedreno.dll";'
new = '#elif defined(__x86_64__)\n    const char *icd_name = "vulkan_freedreno_x64.dll";\n' + old
if new not in s:
    if s.count(old) != 1:
        raise SystemExit('Unexpected DXVK ICD loader')
    p.write_text(s.replace(old, new))
PY
  fi
  cat > "$WORK/$def" <<EOF
LIBRARY $name.dll
EXPORTS
    OpenAdapter10_2
    A740D11SetWsiShell
EOF
  # make reads reference sources from the exported D3D11 tree and clean DXVK from DXVK_PATH.
  make -C "$SRC" -j1 PREFIX="$p" BUILD_DIR="$WORK/build-$arch" DXVK_PATH="$DXVK" WDK_INC="$WDK" UMD_NAME="$name" DEF_FILE="$WORK/$def" EXTRA_LDFLAGS="$extra" EXTRA_FLAGS="-I$WORK -I$SRC/include"
  mkdir -p "$WORK/out/$arch"
  cp "$WORK/build-$arch/dist/$name.dll" "$WORK/out/$arch/$name.dll"
  /opt/llvm-mingw/bin/llvm-readobj --file-headers --coff-imports --coff-exports "$WORK/out/$arch/$name.dll" > "$WORK/out/$arch/$name.readobj.txt"
done
# Preserve the clean tree and log location for the next VKD3D stage.
mkdir -p "$OUT_D3D/dxvk"
printf 'DXVK_WORK=%s\n' "$WORK" | tee "$OUT_D3D/build.env"
for arch in "${arches[@]}"; do
  cp -a "$WORK/out/$arch" "$OUT_D3D/dxvk/"
done
cp "$WORK/inputs.txt" "$OUT_D3D/dxvk-inputs.txt"

