#!/system/bin/sh
set -e
mkdir -p /mnt/win
if ! grep -q " /mnt/win " /proc/mounts; then
  ntfs-3g -o ro /dev/block/by-name/Windows /mnt/win
fi
ls -la /mnt/win/dby_touch_diag.txt /mnt/win/dby_pen_frames.bin /mnt/win/dbydrv/ 2>&1 || true
