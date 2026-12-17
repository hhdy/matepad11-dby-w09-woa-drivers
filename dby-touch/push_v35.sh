#!/system/bin/sh
set -eu
want_sys=01c5b15ee0c192d22480197e84cca001
want_cat=8333659461a60f1fbc8401deb4793919

gsys=$(md5sum /tmp/dby-touch.sys)
gcat=$(md5sum /tmp/dby-touch.cat)
[ "${gsys%% *}" = "$want_sys" ] || { echo "SYS MD5 MISMATCH: ${gsys%% *}" >&2; exit 1; }
[ "${gcat%% *}" = "$want_cat" ] || { echo "CAT MD5 MISMATCH: ${gcat%% *}" >&2; exit 1; }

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
rm -f /tmp/dby-touch.sys /tmp/dby-touch.cat /tmp/push_v35.sh
echo "PUSH_V35_OK"