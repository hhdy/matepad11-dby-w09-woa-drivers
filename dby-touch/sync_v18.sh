#!/system/bin/sh
set -e
mkdir -p /mnt/win
if ! grep -q " /mnt/win " /proc/mounts; then
  ntfs-3g /dev/block/by-name/Windows /mnt/win
fi
if [ ! -d /mnt/win/Windows/System32/drivers ]; then
  echo "ERR_NO_DRIVERS_DIR"
  exit 1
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
rm -f /mnt/win/dby_touch_diag.txt /mnt/win/dby_pen_frames.bin /mnt/win/dbydrv/dby_touch_diag.txt /mnt/win/dbydrv/dby_pen_frames.bin
echo "=== MD5 VERIFY ==="
md5sum /mnt/win/Windows/System32/drivers/dby-touch.sys
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
  md5sum "$d/dby-touch.sys" "$d/dby-touch.cat"
done
sync
umount /mnt/win
echo "DEPLOY_V18_OK"
