#!/system/bin/sh
set -e

echo "=== Verifying /tmp files ==="
for f in dby-touch.sys dby-touch.cat dby-bt.sys dby-bt.cat dby-blflt.sys dby-chg.sys dby-otg.sys; do
  [ -f "/tmp/$f" ] || { echo "MISSING /tmp/$f"; exit 1; }
done
md5sum /tmp/dby-touch.sys /tmp/dby-touch.cat /tmp/dby-bt.sys /tmp/dby-bt.cat /tmp/dby-blflt.sys /tmp/dby-chg.sys /tmp/dby-otg.sys

mkdir -p /mnt/win
if ! mountpoint -q /mnt/win 2>/dev/null; then
  ntfs-3g -o rw /dev/block/by-name/Windows /mnt/win
fi

DRV="/mnt/win/Windows/System32/drivers"
REPO="/mnt/win/Windows/System32/DriverStore/FileRepository"

for s in dby-touch.sys dby-bt.sys dby-blflt.sys dby-chg.sys dby-otg.sys; do
  cp -f "/tmp/$s" "$DRV/$s"
done

for d in "$REPO"/dby-touch.inf_arm64_*; do
  if [ -d "$d" ]; then
    echo "Updating $d"
    cp -f /tmp/dby-touch.sys "$d/dby-touch.sys"
    cp -f /tmp/dby-touch.cat "$d/dby-touch.cat"
  fi
done

for d in "$REPO"/dby-bt.inf_arm64_*; do
  if [ -d "$d" ]; then
    echo "Updating $d"
    cp -f /tmp/dby-bt.sys "$d/dby-bt.sys"
    cp -f /tmp/dby-bt.cat "$d/dby-bt.cat"
  fi
done

sync
echo "=== Verified on Windows partition ==="
md5sum "$DRV/dby-touch.sys" "$DRV/dby-bt.sys" "$DRV/dby-blflt.sys" "$DRV/dby-chg.sys" "$DRV/dby-otg.sys"
for d in "$REPO"/dby-touch.inf_arm64_* "$REPO"/dby-bt.inf_arm64_*; do
  [ -d "$d" ] && md5sum "$d"/*.sys "$d"/*.cat
done

umount /mnt/win
rm -f /tmp/dby-touch.sys /tmp/dby-touch.cat /tmp/dby-bt.sys /tmp/dby-bt.cat /tmp/dby-blflt.sys /tmp/dby-chg.sys /tmp/dby-otg.sys /tmp/push_batch_v36.sh
echo "PUSH_BATCH_V36_OK"