#!/usr/bin/env bash
set -euo pipefail
DBY=/mnt/d/workbuddy/2026-11-25-22-04-11/native_build/dby-gpu-v2/dby-a650-sheng
LOGDIR=/root/mesa-build/sheng-mesa
mkdir -p "$LOGDIR"

sed -i 's/\r$//' "$DBY/umd/mesa/build_mesa27.sh" "$DBY/umd/d3d/build.sh" "$DBY/umd/d3d/build_vkd3d.sh"

echo "=== [1/4] WGL Freedreno all ==="
rm -rf /tmp/mesa27-fd
JOBS=1 MODE=wgl ARCH=all bash "$DBY/umd/mesa/build_mesa27.sh" > "$LOGDIR/step2-wgl.log" 2>&1
echo "=== [1/4] WGL Freedreno DONE ==="

echo "=== [2/4] WGL Zink all ==="
JOBS=1 MODE=zink ARCH=all bash "$DBY/umd/mesa/build_mesa27.sh" > "$LOGDIR/step2-zink.log" 2>&1
echo "=== [2/4] WGL Zink DONE ==="

echo "=== [3/4] DXVK D3D11 all ==="
LATEST_D3D=$(ls -dt /root/mesa-build/sheng-d3d-* 2>/dev/null | head -1 || true)
if [[ -n "$LATEST_D3D" && -s "$LATEST_D3D/inputs.txt" ]]; then
  DXVK_WORK="$LATEST_D3D" ARCH=all bash "$DBY/umd/d3d/build.sh" > "$LOGDIR/step3-dxvk.log" 2>&1
else
  ARCH=all bash "$DBY/umd/d3d/build.sh" > "$LOGDIR/step3-dxvk.log" 2>&1
fi
echo "=== [3/4] DXVK D3D11 DONE ==="

echo "=== [4/4] VKD3D D3D12 all ==="
ARCH=all bash "$DBY/umd/d3d/build_vkd3d.sh" > "$LOGDIR/step3-vkd3d.log" 2>&1
echo "=== [4/4] VKD3D D3D12 DONE ==="

echo "ALL_UMD_STEPS_COMPLETE"
