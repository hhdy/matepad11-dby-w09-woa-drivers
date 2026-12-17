#!/system/bin/sh
set -eu
img=/tmp/dby-boot-r76.img
want=82cd89f96c028cebd4c6d28ced03b3f280fbc93df9d8b5a9090f7e405c2abaca

# 1. Verify & flash r76 boot image
got=$(sha256sum "$img")
[ "${got%% *}" = "$want" ] || { echo "IMG HASH MISMATCH: ${got%% *}" >&2; exit 1; }
size=$(stat -c %s "$img")
[ "$size" -eq 10067968 ] || { echo "UNEXPECTED SIZE $size" >&2; exit 1; }
blocks=$(( (size + 1048575) / 1048576 ))
dd if="$img" of=/dev/block/by-name/boot bs=1048576 count=$blocks conv=fsync 2>/dev/null
sync
dd if=/dev/block/by-name/boot of=/tmp/r76-rb.img bs=1048576 count=$blocks 2>/dev/null
back=$(head -c "$size" /tmp/r76-rb.img | sha256sum)
[ "${back%% *}" = "$want" ] || { echo "READBACK MISMATCH: ${back%% *}" >&2; exit 1; }
rm -f /tmp/r76-rb.img
echo "BOOT_R76_VERIFIED=$want"

# 2. Mount Windows rw (never norecover) and deploy firmware + driver package
mkdir -p /mnt/win
ntfs-3g -o rw /dev/block/by-name/Windows /mnt/win
rm -rf /mnt/win/Windows/System32/drivers/dby-sensors /mnt/win/dby-sensors-pkg
mkdir -p /mnt/win/Windows/System32/drivers/dby-sensors /mnt/win/dby-sensors-pkg /tmp/stg_ext
tar -xf /tmp/dby_sensors_stage.tar -C /tmp/stg_ext
cp -r /tmp/stg_ext/drivers/dby-sensors/. /mnt/win/Windows/System32/drivers/dby-sensors/
cp -r /tmp/stg_ext/pkg/. /mnt/win/dby-sensors-pkg/
sync

echo "=== VERIFY WINDOWS FILES ==="
md5sum /mnt/win/dby-sensors-pkg/dby-sensors.sys /mnt/win/dby-sensors-pkg/dby-sensors.cat
echo "SLPI_FILES=$(ls /mnt/win/Windows/System32/drivers/dby-sensors/slpi* | wc -l)"
echo "REG_FILES=$(ls /mnt/win/Windows/System32/drivers/dby-sensors/persist_sensors/registry/registry | wc -l)"

umount /mnt/win
rm -rf /tmp/stg_ext /tmp/dby_sensors_stage.tar /tmp/dby-boot-r76.img /tmp/deploy_r76_sensors.sh
echo "DEPLOY_ALL_OK"