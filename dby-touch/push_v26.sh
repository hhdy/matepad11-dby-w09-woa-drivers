#!/sbin/sh
set -e
mkdir -p /mnt/win
if ! mount | grep -q " /mnt/win "; then
  /system/bin/ntfs-3g -o rw /dev/block/by-name/Windows /mnt/win
fi
rm -f /mnt/win/Windows/Temp/dby_touch_diag.txt
cp -f /tmp/dby-touch.sys /mnt/win/Windows/System32/drivers/dby-touch.sys
mkdir -p /mnt/win/dbydrv
cp -f /tmp/dby-pen.exe /mnt/win/dbydrv/dby-pen.exe
COUNT=0
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
  if [ -d "$d" ]; then
    cp -f /tmp/dby-touch.sys "$d/dby-touch.sys"
    cp -f /tmp/dby-touch.cat "$d/dby-touch.cat"
    COUNT=$((COUNT+1))
  fi
done
echo "UPDATED_STORES=$COUNT"
md5sum /mnt/win/Windows/System32/drivers/dby-touch.sys /mnt/win/dbydrv/dby-pen.exe /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*/dby-touch.sys /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*/dby-touch.cat
sync
umount /mnt/win
echo "PUSH_OK"