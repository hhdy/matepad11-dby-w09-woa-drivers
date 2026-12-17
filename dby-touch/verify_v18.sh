#!/system/bin/sh
set -e
md5sum /mnt/win/Windows/System32/drivers/dby-touch.sys
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
  if [ -d "$d" ]; then
    md5sum "$d/dby-touch.sys" "$d/dby-touch.cat"
  fi
done
sync
umount /mnt/win
echo "DEPLOY_V18_OK"
