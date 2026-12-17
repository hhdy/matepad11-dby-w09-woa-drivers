#!/system/bin/sh
set -eu
mkdir -p /mnt/win
ntfs-3g -o rw /dev/block/by-name/Windows /mnt/win

mkdir -p /mnt/win/dby-sensors-pkg
cp /tmp/dby-sensors.sys /mnt/win/dby-sensors-pkg/dby-sensors.sys
cp /tmp/dby-sensors.inf /mnt/win/dby-sensors-pkg/dby-sensors.inf
cp /tmp/dby-sensors.cat /mnt/win/dby-sensors-pkg/dby-sensors.cat

if [ -f /mnt/win/Windows/System32/drivers/dby-sensors.sys ]; then
  cp /tmp/dby-sensors.sys /mnt/win/Windows/System32/drivers/dby-sensors.sys
fi

for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-sensors.inf_*; do
  if [ -d "$d" ]; then
    cp /tmp/dby-sensors.sys "$d/dby-sensors.sys"
    cp /tmp/dby-sensors.inf "$d/dby-sensors.inf"
    cp /tmp/dby-sensors.cat "$d/dby-sensors.cat"
    echo "SYNCED_DS=$d"
  fi
done

sync
md5sum /mnt/win/dby-sensors-pkg/dby-sensors.sys /mnt/win/dby-sensors-pkg/dby-sensors.cat /mnt/win/Windows/System32/drivers/dby-sensors.sys
umount /mnt/win
rm -f /tmp/dby-sensors.sys /tmp/dby-sensors.inf /tmp/dby-sensors.cat /tmp/update_sensors_v2.sh
echo "UPDATE_V2_OK"