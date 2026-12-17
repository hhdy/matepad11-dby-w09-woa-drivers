#!/system/bin/sh
set -e
mkdir -p /mnt/win
if ! grep -q " /mnt/win " /proc/mounts; then
  ntfs-3g /dev/block/by-name/Windows /mnt/win
fi
cp -f /tmp/dby-touch.sys /mnt/win/Windows/System32/drivers/dby-touch.sys
COUNT=0
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
  if [ -d "$d" ]; then
    cp -f /tmp/dby-touch.sys "$d/dby-touch.sys"
    cp -f /tmp/dby-touch.cat "$d/dby-touch.cat"
    COUNT=$((COUNT+1))
  fi
done
echo "SYNCED_DRIVERSTORE_DIRS=$COUNT"
if [ "$COUNT" -eq 0 ]; then echo "ERR_NO_DRIVERSTORE"; exit 1; fi
cp -f /tmp/dby-pen.exe /mnt/win/dbydrv/dby-pen.exe
for p in /mnt/win/Users/*/Desktop/dby-pen.exe; do
  if [ -f "$p" ]; then cp -f /tmp/dby-pen.exe "$p"; fi
done
rm -f /mnt/win/Windows/Temp/dby_touch_diag.txt /mnt/win/Windows/Temp/dby_pen_frames.bin
echo "=== MD5 VERIFY ==="
md5sum /mnt/win/Windows/System32/drivers/dby-touch.sys /mnt/win/dbydrv/dby-pen.exe
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
  if [ -d "$d" ]; then
    md5sum "$d/dby-touch.sys" "$d/dby-touch.cat"
  fi
done
sync
umount /mnt/win
echo "DEPLOY_V20_OK"
