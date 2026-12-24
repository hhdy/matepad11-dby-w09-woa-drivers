#!/usr/bin/env bash
set -euo pipefail

ARCH="${1:?Usage: $0 arm64|x64|x86}"
export PATH="/opt/llvm-mingw/bin:/usr/local/bin:/usr/bin:/bin"

VKD3D_SRC="/root/mesa-build/dby-v2/vkd3d-proton"
D12_SRC="/root/mesa-build/dby-v2/d3d12-umd"
WDK_INC="/root/mesa-build/dby-v2/wdk-10.0.26100.0"
OUT_DIR="/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/umd/out_d3d12"
BUILD_DIR="/root/mesa-build/dby-v2/build-vkd3d-${ARCH}"
mkdir -p "$OUT_DIR"

case "$ARCH" in
  arm64)
    CROSS="/root/mesa-build/dby-v2/d3d12-arm64.ini"
    CXX="/opt/llvm-mingw/bin/aarch64-w64-mingw32-clang++"
    DLL_NAME="dby_d3d12umd.dll"
    ;;
  x64)
    CROSS="/root/mesa-build/dby-v2/d3d12-x64.ini"
    CXX="/opt/llvm-mingw/bin/x86_64-w64-mingw32-clang++"
    DLL_NAME="dby_d3d12umd_x64.dll"
    ;;
  x86)
    CROSS="/root/mesa-build/dby-v2/d3d12-x86.ini"
    CXX="/opt/llvm-mingw/bin/i686-w64-mingw32-clang++"
    DLL_NAME="dby_d3d12umd_x86.dll"
    ;;
  *)
    echo "Unknown arch: $ARCH" >&2
    exit 1
    ;;
esac

if [ ! -f "$BUILD_DIR/build.ninja" ]; then
  meson setup "$BUILD_DIR" "$VKD3D_SRC" \
    --cross-file "$CROSS" \
    --buildtype=release \
    -Denable_tests=false \
    -Denable_extras=false \
    -Denable_profiling=false \
    -Denable_renderdoc=false \
    -Denable_descriptor_qa=false \
    -Denable_trace=auto
fi

ninja -C "$BUILD_DIR" -j"$(nproc)"

# Collect all built static libraries from vkd3d-proton
STATIC_LIBS=$(find "$BUILD_DIR" -name "*.a" | sort)
echo "Static libs for $ARCH:"
echo "$STATIC_LIBS"

# Create .def file
DEF_FILE="$BUILD_DIR/dby_d3d12umd.def"
cat > "$DEF_FILE" << EOF
LIBRARY ${DLL_NAME%.dll}
EXPORTS
    OpenAdapter12
EOF

# Compile WDDM D3D12 UMD frontend (dby_d3d12umd.cpp)
OBJ_FILE="$BUILD_DIR/dby_d3d12umd.o"
"$CXX" -c -O2 -std=c++17 \
  -Wno-unknown-pragmas -Wno-missing-braces -Wno-unused-function -Wno-deprecated-declarations \
  -I"$D12_SRC" \
  -idirafter "$WDK_INC/um" \
  -idirafter "$WDK_INC/shared" \
  -o "$OBJ_FILE" \
  "$D12_SRC/dby_d3d12umd.cpp"

# Link final DLL with zero external CRT/libstdc++ deps and zero d3d12.dll/dxgi.dll imports
"$CXX" -shared -O2 \
  -static -static-libgcc -static-libstdc++ \
  -Wl,--enable-stdcall-fixup \
  -Wl,--kill-at \
  -o "$OUT_DIR/$DLL_NAME" \
  "$OBJ_FILE" \
  "$DEF_FILE" \
  -Wl,--start-group $STATIC_LIBS -Wl,--end-group \
  -lgdi32 -lversion -lpathcch -lpsapi -lntdll -lkernel32 -luser32 -ladvapi32 -lpthread

ls -lh "$OUT_DIR/$DLL_NAME"
echo "BUILD_D3D12_${ARCH}_OK"
