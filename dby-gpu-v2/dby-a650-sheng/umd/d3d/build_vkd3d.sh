#!/usr/bin/env bash
set -euo pipefail
export PATH=/opt/llvm-mingw/bin:/usr/local/bin:/usr/bin:/bin
ROOT=/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2
WORK=${1:-$(ls -dt /root/mesa-build/sheng-d3d-* 2>/dev/null | head -1)}
if [ -z "$WORK" ] || [ ! -f "$WORK/inputs.txt" ]; then echo 'run build.sh first or pass a sheng-d3d workspace' >&2; exit 2; fi
PATCHES="$ROOT/dby-a650-sheng/umd/d3d"
VK="$WORK/vkd3d-dby"
if [[ ! -f "$VK/.patched" ]]; then
  [[ ! -e "$VK" ]] || { echo "incomplete $VK"; exit 2; }
  (cd "$WORK" && python3 - <<'PY'
from pathlib import Path
from prepare import export, PINS
export(Path('/root/mesa-build/dby-v2/vkd3d-proton'), PINS['vkd3d-proton'],
       Path.cwd()/'vkd3d-dby', Path.cwd()/'d12-inputs.txt')
PY
  )
  git -C "$VK" apply "$PATCHES/vkd3d-dby.patch"
  git -C "$VK/subprojects/dxil-spirv" apply "$PATCHES/dxil-dby.patch"
  touch "$VK/.patched"
fi
cp "$PATCHES/wddm_bridge_helpers.c" "$VK/libs/vkd3d/"
D12="$WORK/Adreno740-D3D12-VKD3D"
WDK=/root/mesa-build/dby-v2/wdk-10.0.26100.0
mkdir -p "$WORK/kmd/src" "$WORK/out/vkd3d"
cp "$ROOT/dby-a650-sheng/src/adreno740_escape.h" "$WORK/kmd/src/adreno740_escape.h"
cp "$ROOT/dby-a650-sheng/src/msm_drm_k.h" "$WORK/kmd/src/msm_drm_k.h"
cp "$D12/a740_d12_vkd3d.c" "$VK/libs/vkd3d/a740_d12_vkd3d.c"
cp "$D12/a740_d12_vkd3d.h" "$VK/libs/vkd3d/a740_d12_vkd3d.h"
# Replace the x64 ICD fallback while preserving ARM64 and x86 names.
python3 - "$VK/libs/vkd3d/a740_d12_vkd3d.c" <<'PY'
from pathlib import Path
p=Path(__import__('sys').argv[1]); s=p.read_text()
s=s.replace('''#ifdef _WIN64\n    const char *icdName = "vulkan_freedreno.dll";\n#else\n    const char *icdName = "vulkan_freedreno_x86.dll";\n#endif''','''#if defined(__x86_64__) || defined(_M_AMD64)\n    const char *icdName = "vulkan_freedreno_x64.dll";\n#elif defined(_WIN64)\n    const char *icdName = "vulkan_freedreno.dll";\n#else\n    const char *icdName = "vulkan_freedreno_x86.dll";\n#endif''')
p.write_text(s)
PY
case "${ARCH:-all}" in
  all) arches=(arm64 x64 x86);;
  arm64|x64|x86) arches=("$ARCH");;
  *) exit 2;;
esac
for arch in "${arches[@]}"; do
  case "$arch" in
    arm64) t=aarch64; p=aarch64-w64-mingw32; cpu_family=aarch64; cpu=aarch64; name=dby_d3d12umd;;
    x64) t=x86_64; p=x86_64-w64-mingw32; cpu_family=x86_64; cpu=x86_64; name=dby_d3d12umd_x64;;
    x86) t=i686; p=i686-w64-mingw32; cpu_family=x86; cpu=i686; name=dby_d3d12umd_x86;;
  esac
  cross="$WORK/d3d12-$arch.ini"
  cat > "$cross" <<EOF
[binaries]
c = '/opt/llvm-mingw/bin/${p}-clang'
cpp = '/opt/llvm-mingw/bin/${p}-clang++'
ar = '/opt/llvm-mingw/bin/llvm-ar'
strip = '/opt/llvm-mingw/bin/llvm-strip'
windres = '/opt/llvm-mingw/bin/${p}-windres'
widl = '/opt/llvm-mingw/bin/${p}-widl'
[built-in options]
c_link_args = ['-static', '-static-libgcc']
cpp_link_args = ['-static', '-static-libgcc', '-static-libstdc++']
[host_machine]
system = 'windows'
cpu_family = '$cpu_family'
cpu = '$cpu'
endian = 'little'
EOF
  bd="$WORK/build-vkd3d-$arch"
  if [ ! -f "$bd/build.ninja" ]; then meson setup "$bd" "$VK" --cross-file "$cross" --buildtype=release -Denable_tests=false -Denable_extras=false -Denable_profiling=false -Denable_renderdoc=false -Denable_descriptor_qa=false -Denable_trace=auto; fi
  ninja -C "$bd" -j1
  mkdir -p "$WORK/d12src/kmd/src"
  cp "$ROOT/dby-a650-sheng/src/adreno740_escape.h" "$WORK/d12src/kmd/src/adreno740_escape.h"
  cp "$ROOT/dby-a650-sheng/src/msm_drm_k.h" "$WORK/d12src/kmd/src/msm_drm_k.h"
  cp "$ROOT/dby-a650-sheng/a740_pm4.h" "$WORK/d12src/kmd/a740_pm4.h"
  cp "$D12/a740_d12_vkd3d.h" "$D12/a740_dxbc_wrap.h" "$WORK/d12src/"
  cp "$D12/adreno740_d3d12umd.cpp" "$WORK/d12src/dby_d3d12umd.cpp"
  sed -i 's|"../../kmd/a740_pm4.h"|"kmd/a740_pm4.h"|g; s|"../../kmd/src/adreno740_escape.h"|"kmd/src/adreno740_escape.h"|g; s|"../../kmd/src/msm_drm_k.h"|"kmd/src/msm_drm_k.h"|g' "$WORK/d12src/dby_d3d12umd.cpp"
  python3 "$PATCHES/patch_dby_d3d12umd.py" "$WORK/d12src/dby_d3d12umd.cpp"
  obj="$WORK/d12src/dby_d3d12umd.o"
  "$p-clang++" -c -O2 -std=c++17 -I"$WORK/d12src" -idirafter "$WDK/um" -idirafter "$WDK/shared" -o "$obj" "$WORK/d12src/dby_d3d12umd.cpp"
  def="$WORK/$name.def"; printf 'LIBRARY %s\nEXPORTS\n    OpenAdapter12\n' "$name.dll" > "$def"
  libs=$(find "$bd" -name '*.a' | sort)
  "$p-clang++" -shared -O2 -static -static-libgcc -static-libstdc++ -Wl,--enable-stdcall-fixup -Wl,--kill-at -o "$WORK/out/vkd3d/$name.dll" "$obj" "$def" -Wl,--start-group $libs -Wl,--end-group -lgdi32 -lversion -lpathcch -lpsapi -lntdll -lkernel32 -luser32 -ladvapi32 -lpthread
  /opt/llvm-mingw/bin/llvm-readobj --file-headers --coff-imports --coff-exports "$WORK/out/vkd3d/$name.dll" > "$WORK/out/vkd3d/$name.readobj.txt"
done
mkdir -p "$ROOT/dby-a650-sheng/out/umd/d3d/vkd3d"
cp -a "$WORK/out/vkd3d/." "$ROOT/dby-a650-sheng/out/umd/d3d/vkd3d/"
printf 'VKD3D_WORK=%s\n' "$WORK" | tee "$ROOT/dby-a650-sheng/out/umd/d3d/vkd3d/build.env"
