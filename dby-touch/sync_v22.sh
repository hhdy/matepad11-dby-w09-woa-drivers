#!/sbin/sh
set -e
mkdir -p /mnt/win
if ! mount | grep -q " /mnt/win "; then
  ntfs-3g /dev/block/by-name/Windows /mnt/win
fi

cp /tmp/dby-touch.sys /mnt/win/Windows/System32/drivers/dby-touch.sys
count=0
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
  if [ -d "$d" ]; then
    cp /tmp/dby-touch.sys "$d/dby-touch.sys"
    cp /tmp/dby-touch.cat "$d/dby-touch.cat"
    count=$((count + 1))
  fi
done
echo "DriverStore dirs updated: $count"

mkdir -p /mnt/win/dbydrv
cp /tmp/dby-pen.exe /mnt/win/dbydrv/dby-pen.exe
rm -f /mnt/win/Windows/Temp/dby_touch_diag.txt

echo "=== MD5 VERIFY ==="
md5sum /mnt/win/Windows/System32/drivers/dby-touch.sys
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
  if [ -d "$d" ]; then
    md5sum "$d/dby-touch.sys" "$d/dby-touch.cat"
  fi
done
md5sum /mnt/win/dbydrv/dby-pen.exe

sync
umount /mnt/win
echo "=== SYNC AND UMOUNT OK ==="