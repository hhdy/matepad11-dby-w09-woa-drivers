#!/usr/bin/env bash
set -euo pipefail

export PATH=/opt/llvm-mingw/bin:$PATH
SRC_DIR=/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/umd-dxvk
DXVK_PATH=/root/mesa-build/dby-v2/dxvk-umd
WDK_LINK=/root/mesa-build/dby-v2/wdk-10.0.26100.0
ln -sfn '/mnt/c/Program Files (x86)/Windows Kits/10/Include/10.0.26100.0' "$WDK_LINK"

ARCH="${1:-all}"
JOBS=$(nproc)

build_one() {
    local prefix="$1"
    local build_dir="$2"
    local umd_name="$3"
    local def_file="$4"
    local out_subdir="$5"

    echo "=== Building $umd_name ($prefix) with -j$JOBS ==="
    make -C "$SRC_DIR" -j"$JOBS" \
        PREFIX="$prefix" \
        BUILD_DIR="$build_dir" \
        DXVK_PATH="$DXVK_PATH" \
        WDK_INC="$WDK_LINK" \
        UMD_NAME="$umd_name" \
        DEF_FILE="$def_file" EXTRA_LDFLAGS="${6:-}"

    mkdir -p "$SRC_DIR/out/$out_subdir"
    cp -f "$build_dir/dist/$umd_name.dll" "$SRC_DIR/out/$out_subdir/$umd_name.dll"
    ls -lh "$SRC_DIR/out/$out_subdir/$umd_name.dll"
    echo "--- Imports ($umd_name.dll) ---"
    llvm-readobj --coff-imports "$SRC_DIR/out/$out_subdir/$umd_name.dll" | grep "Name:" || true
    echo "--- Exports ($umd_name.dll) ---"
    llvm-readobj --coff-exports "$SRC_DIR/out/$out_subdir/$umd_name.dll" | grep "Name:" || true
}

if [[ "$ARCH" == "arm64" || "$ARCH" == "all" ]]; then
    build_one "aarch64-w64-mingw32" "/root/mesa-build/dby-v2/build-dxvk-arm64" "dby_d3d11umd" "dby_d3d11umd.def" "arm64"
fi

if [[ "$ARCH" == "x64" || "$ARCH" == "all" ]]; then
    build_one "x86_64-w64-mingw32" "/root/mesa-build/dby-v2/build-dxvk-x64" "dby_d3d11umd_x64" "dby_d3d11umd_x64.def" "x64"
fi

if [[ "$ARCH" == "x86" || "$ARCH" == "all" ]]; then
    build_one "i686-w64-mingw32" "/root/mesa-build/dby-v2/build-dxvk-x86" "dby_d3d11umd_x86" "dby_d3d11umd_x86.def" "x86" "-Wl,--kill-at"
fi

echo "=== BUILD COMPLETE ($ARCH) ==="
