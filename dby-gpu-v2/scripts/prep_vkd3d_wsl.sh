#!/usr/bin/env bash
set -euo pipefail

export PATH="/opt/llvm-mingw/bin:/usr/local/bin:/usr/bin:/bin"
VKD3D_SRC="/root/mesa-build/dby-v2/vkd3d-proton"
D12_SRC="/root/mesa-build/dby-v2/d3d12-umd"
KMD_WDDM="/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/kmd/wddm"
OUT_DIR="/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/umd/out_d3d12"
WDK_INC="/root/mesa-build/dby-v2/wdk-10.0.26100.0"

mkdir -p "$OUT_DIR"

# 1. Copy and patch a740_d12_vkd3d.c/.h into vkd3d-proton/libs/vkd3d/
cp "$D12_SRC/a740_d12_vkd3d.c" "$VKD3D_SRC/libs/vkd3d/"
cp "$D12_SRC/a740_d12_vkd3d.h" "$VKD3D_SRC/libs/vkd3d/"

python3 - << 'PYEOF'
from pathlib import Path
p = Path('/root/mesa-build/dby-v2/vkd3d-proton/libs/vkd3d/a740_d12_vkd3d.c')
txt = p.read_text()
old = '''#ifdef _WIN64
    const char *icdName = "vulkan_freedreno.dll";
#else
    const char *icdName = "vulkan_freedreno_x86.dll";
#endif'''
new = '''#if defined(__x86_64__) || defined(_M_AMD64)
    const char *icdName = "vulkan_freedreno_x64.dll";
#elif defined(_WIN64)
    const char *icdName = "vulkan_freedreno.dll";
#else
    const char *icdName = "vulkan_freedreno_x86.dll";
#endif'''
if new not in txt:
    assert old in txt, 'icdName anchor not found'
    p.write_text(txt.replace(old, new, 1))
    print('Patched a740_d12_vkd3d.c for x64 vulkan_freedreno_x64.dll')
else:
    print('a740_d12_vkd3d.c already patched')
PYEOF

# 2. Apply SharkyWoA WDDM UMD static patches to vkd3d-proton
python3 "$D12_SRC/apply_vkd3d_wddm.py" "$VKD3D_SRC"

# 3. Create meson cross files with widl
cat > /root/mesa-build/dby-v2/d3d12-arm64.ini << 'EOF'
[binaries]
c = '/opt/llvm-mingw/bin/aarch64-w64-mingw32-clang'
cpp = '/opt/llvm-mingw/bin/aarch64-w64-mingw32-clang++'
ar = '/opt/llvm-mingw/bin/llvm-ar'
strip = '/opt/llvm-mingw/bin/llvm-strip'
windres = '/opt/llvm-mingw/bin/aarch64-w64-mingw32-windres'
widl = '/opt/llvm-mingw/bin/aarch64-w64-mingw32-widl'
[built-in options]
c_link_args = ['-static', '-static-libgcc']
cpp_link_args = ['-static', '-static-libgcc', '-static-libstdc++']
[host_machine]
system = 'windows'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
EOF

cat > /root/mesa-build/dby-v2/d3d12-x64.ini << 'EOF'
[binaries]
c = '/opt/llvm-mingw/bin/x86_64-w64-mingw32-clang'
cpp = '/opt/llvm-mingw/bin/x86_64-w64-mingw32-clang++'
ar = '/opt/llvm-mingw/bin/llvm-ar'
strip = '/opt/llvm-mingw/bin/llvm-strip'
windres = '/opt/llvm-mingw/bin/x86_64-w64-mingw32-windres'
widl = '/opt/llvm-mingw/bin/x86_64-w64-mingw32-widl'
[built-in options]
c_link_args = ['-static', '-static-libgcc']
cpp_link_args = ['-static', '-static-libgcc', '-static-libstdc++']
[host_machine]
system = 'windows'
cpu_family = 'x86_64'
cpu = 'x86_64'
endian = 'little'
EOF

cat > /root/mesa-build/dby-v2/d3d12-x86.ini << 'EOF'
[binaries]
c = '/opt/llvm-mingw/bin/i686-w64-mingw32-clang'
cpp = '/opt/llvm-mingw/bin/i686-w64-mingw32-clang++'
ar = '/opt/llvm-mingw/bin/llvm-ar'
strip = '/opt/llvm-mingw/bin/llvm-strip'
windres = '/opt/llvm-mingw/bin/i686-w64-mingw32-windres'
widl = '/opt/llvm-mingw/bin/i686-w64-mingw32-widl'
[built-in options]
c_link_args = ['-static', '-static-libgcc']
cpp_link_args = ['-static', '-static-libgcc', '-static-libstdc++']
[host_machine]
system = 'windows'
cpu_family = 'x86'
cpu = 'i686'
endian = 'little'
EOF

# 4. Prepare KMD header shims for adreno740_d3d12umd.cpp
mkdir -p /root/mesa-build/dby-v2/d3d12-umd/kmd/src
cp "$KMD_WDDM/dby_escape.h" /root/mesa-build/dby-v2/d3d12-umd/kmd/src/adreno740_escape.h
cp "$KMD_WDDM/msm_drm_k.h" /root/mesa-build/dby-v2/d3d12-umd/kmd/src/msm_drm_k.h
cat > /root/mesa-build/dby-v2/d3d12-umd/kmd/a740_pm4.h << 'EOF'
#pragma once
EOF

# Adjust relative #include paths in a copy of adreno740_d3d12umd.cpp
cp "$D12_SRC/adreno740_d3d12umd.cpp" "$D12_SRC/dby_d3d12umd.cpp"
sed -i 's|"../../kmd/a740_pm4.h"|"kmd/a740_pm4.h"|g' "$D12_SRC/dby_d3d12umd.cpp"
sed -i 's|"../../kmd/src/adreno740_escape.h"|"kmd/src/adreno740_escape.h"|g' "$D12_SRC/dby_d3d12umd.cpp"
sed -i 's|"../../kmd/src/msm_drm_k.h"|"kmd/src/msm_drm_k.h"|g' "$D12_SRC/dby_d3d12umd.cpp"

echo "PREP_VKD3D_OK"
