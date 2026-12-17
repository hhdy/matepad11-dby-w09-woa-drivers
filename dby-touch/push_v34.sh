#!/system/bin/sh
set -eu
want_sys=fa23951805f1e39407dae8f13ad4f689
want_cat=40154d0cbb42679e6129b51ac5af5240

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
rm -f /tmp/dby-touch.sys /tmp/dby-touch.cat /tmp/push_v34.sh
echo "PUSH_V34_OK"