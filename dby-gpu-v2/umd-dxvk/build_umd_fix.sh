#!/usr/bin/env bash
set -euo pipefail
export PATH="/opt/llvm-mingw/bin:$PATH"

python3 - << 'PY'
p1 = '/root/mesa-build/dby-v2/dxvk-umd/src/dxvk/dxvk_memory.cpp'
s1 = open(p1, 'r', encoding='utf-8').read()
if 'constexpr VkDeviceSize UmaMinChunkSize = 2ull << 20;' in s1:
    assert s1.count('constexpr VkDeviceSize UmaMinChunkSize = 2ull << 20;') == 2
    s1 = s1.replace('constexpr VkDeviceSize UmaMinChunkSize = 2ull << 20;', 'constexpr VkDeviceSize UmaMinChunkSize = 4ull << 20;')
if 'auto idleLimit = isUma ? std::chrono::seconds(5) : std::chrono::seconds(20);' in s1:
    s1 = s1.replace('auto idleLimit = isUma ? std::chrono::seconds(5) : std::chrono::seconds(20);', 'auto idleLimit = isUma ? std::chrono::seconds(60) : std::chrono::seconds(20);')
open(p1, 'w', encoding='utf-8').write(s1)

p2 = '/root/mesa-build/dby-v2/dxvk-umd/src/dxvk/dxvk_queue.cpp'
s2 = open(p2, 'r', encoding='utf-8').read()
if 'm_appendCond.wait_for(lock, std::chrono::seconds(5), [this] {' in s2:
    s2 = s2.replace('m_appendCond.wait_for(lock, std::chrono::seconds(5), [this] {', 'm_appendCond.wait_for(lock, std::chrono::seconds(300), [this] {')
open(p2, 'w', encoding='utf-8').write(s2)

p3 = '/root/mesa-build/dby-v2/dxvk-umd/src/d3d11/d3d11_context_imm.cpp'
s3 = open(p3, 'r', encoding='utf-8').read()
old_map = '''      if (pResource->Desc()->Usage         == D3D11_USAGE_DEFAULT
       && pResource->Desc()->TextureLayout == D3D11_TEXTURE_LAYOUT_UNDEFINED)
        return E_INVALIDARG;'''
new_map = '''      if (pResource->Desc()->Usage         == D3D11_USAGE_DEFAULT
       && pResource->Desc()->TextureLayout == D3D11_TEXTURE_LAYOUT_UNDEFINED
       && mapMode != D3D11_COMMON_TEXTURE_MAP_MODE_BUFFER)
        return E_INVALIDARG;'''
if old_map in s3:
    s3 = s3.replace(old_map, new_map, 1)
    open(p3, 'w', encoding='utf-8').write(s3)
print('DXVK_SRC_PATCH_OK')
PY

cd /mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/umd-dxvk
ls -la *.def

make -j8 PREFIX=aarch64-w64-mingw32 BUILD_DIR=/root/mesa-build/dby-v2/build-dxvk-arm64 DXVK_PATH=/root/mesa-build/dby-v2/dxvk-umd WDK_INC=/root/mesa-build/dby-v2/wdk-10.0.26100.0 UMD_NAME=dby_d3d11umd DEF_FILE=adreno740_d3d11umd.def
make -j8 PREFIX=x86_64-w64-mingw32 BUILD_DIR=/root/mesa-build/dby-v2/build-dxvk-x64 DXVK_PATH=/root/mesa-build/dby-v2/dxvk-umd WDK_INC=/root/mesa-build/dby-v2/wdk-10.0.26100.0 UMD_NAME=dby_d3d11umd_x64 DEF_FILE=adreno740_d3d11umd.def
make -j8 PREFIX=i686-w64-mingw32 BUILD_DIR=/root/mesa-build/dby-v2/build-dxvk-x86 DXVK_PATH=/root/mesa-build/dby-v2/dxvk-umd WDK_INC=/root/mesa-build/dby-v2/wdk-10.0.26100.0 UMD_NAME=dby_d3d11umd_x86 DEF_FILE=adreno740_d3d11umd_x86.def EXTRA_LDFLAGS=-Wl,--kill-at

cp /root/mesa-build/dby-v2/build-dxvk-arm64/dist/dby_d3d11umd.dll ./dby_d3d11umd_new.dll
cp /root/mesa-build/dby-v2/build-dxvk-x64/dist/dby_d3d11umd_x64.dll ./dby_d3d11umd_x64_new.dll
cp /root/mesa-build/dby-v2/build-dxvk-x86/dist/dby_d3d11umd_x86.dll ./dby_d3d11umd_x86_new.dll
sha256sum ./dby_d3d11umd_new.dll ./dby_d3d11umd_x64_new.dll ./dby_d3d11umd_x86_new.dll
echo "UMD_ALL_3_BUILT_OK"
