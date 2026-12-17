#!/system/bin/sh
set -eu
img=/tmp/dby-boot-r77.img
want_img=d9c81229ff8979e609a76f22a09d6119217351b47d5b4b7a23a3b49d228e80ea
want_sys=5a7ff3d6dd6e6f0a693aac687171aefb
want_cat=839853fdf5848b62e1e14febf87ad7c1

# 1. Verify & flash r77-slate boot image
got=$(sha256sum "$img")
[ "${got%% *}" = "$want_img" ] || { echo "IMG HASH MISMATCH: ${got%% *}" >&2; exit 1; }
size=$(stat -c %s "$img")
[ "$size" -eq 10067968 ] || { echo "UNEXPECTED SIZE $size" >&2; exit 1; }
blocks=$(( (size + 1048575) / 1048576 ))
dd if="$img" of=/dev/block/by-name/boot bs=1048576 count=$blocks conv=fsync 2>/dev/null
sync
dd if=/dev/block/by-name/boot of=/tmp/r77-rb.img bs=1048576 count=$blocks 2>/dev/null
back=$(head -c "$size" /tmp/r77-rb.img | sha256sum)
[ "${back%% *}" = "$want_img" ] || { echo "READBACK MISMATCH: ${back%% *}" >&2; exit 1; }
rm -f /tmp/r77-rb.img
echo "BOOT_R77_VERIFIED=$want_img"

# 2. Verify staged dby-touch v33
gsys=$(md5sum /tmp/dby-touch.sys)
gcat=$(md5sum /tmp/dby-touch.cat)
[ "${gsys%% *}" = "$want_sys" ] || { echo "SYS MD5 MISMATCH: ${gsys%% *}" >&2; exit 1; }
[ "${gcat%% *}" = "$want_cat" ] || { echo "CAT MD5 MISMATCH: ${gcat%% *}" >&2; exit 1; }

# 3. Mount Windows rw (never norecover) and sync System32\drivers + all DriverStore copies
mkdir -p /mnt/win
ntfs-3g -o rw /dev/block/by-name/Windows /mnt/win
cp -f /tmp/dby-touch.sys /mnt/win/Windows/System32/drivers/dby-touch.sys
updated=0
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
    if [ -d "$d" ]; then
        cp -f /tmp/dby-touch.sys "$d/dby-touch.sys"
        cp -f /tmp/dby-touch.cat "$d/dby-touch.cat"
        updated=$((updated + 1))
    fi
done
sync

echo "UPDATED_STORES=$updated"
md5sum /mnt/win/Windows/System32/drivers/dby-touch.sys
for d in /mnt/win/Windows/System32/DriverStore/FileRepository/dby-touch.inf_arm64_*; do
    if [ -d "$d" ]; then
        md5sum "$d/dby-touch.sys" "$d/dby-touch.cat"
    fi
done | head -n 4

umount /mnt/win
rm -f /tmp/dby-boot-r77.img /tmp/dby-touch.sys /tmp/dby-touch.cat /tmp/deploy_r77_v33.sh
echo "DEPLOY_R77_V33_OK"