#!/sbin/sh
set -e
mkdir -p /mnt/win
mountpoint -q /mnt/win || ntfs-3g /dev/block/by-name/Windows /mnt/win
cp /tmp/dby-touch.sys /mnt/win/Windows/System32/drivers/dby-touch.sys
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
  if [ -d "$d" ]; then
    cp /tmp/dby-touch.sys "$d/dby-touch.sys"
    cp /tmp/dby-touch.cat "$d/dby-touch.cat"
  fi
done
rm -f /mnt/win/Windows/Temp/dby_touch_diag.txt
echo "=== MD5 VERIFY ==="
md5sum /mnt/win/Windows/System32/drivers/dby-touch.sys /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*/dby-touch.sys
sync
umount /mnt/win
echo "SYNC_V21_OK"