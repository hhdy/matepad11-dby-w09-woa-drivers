#!/system/bin/sh
# Stage dby-batt driver package into C:\dbydrv\dby-batt so that, after rebooting
# back into Windows, install-dby-batt.cmd can be run directly from the tablet.
set -eu

BY=/dev/block/by-name/Windows
[ "$(readlink "$BY")" = /dev/block/sda42 ] || {
    echo "ABORT: Windows partition is not sda42 (got $(readlink "$BY"))" >&2
    exit 1
}

MNT=/tmp/dbywin
mkdir -p "$MNT"
if mountpoint -q "$MNT"; then umount "$MNT"; fi

if ! ntfs-3g -o rw "$BY" "$MNT" 2>/tmp/ntfs.err; then
    if grep -qi 'hiberfil\|hibernat' /tmp/ntfs.err; then
        echo "NOTE: volume is hibernated (Fast Startup). Removing hiberfil.sys..."
        ntfs-3g -o rw,remove_hiberfile "$BY" "$MNT" || {
            echo "ABORT: still cannot mount read-write." >&2
            cat /tmp/ntfs.err >&2
            exit 2
        }
    else
        echo "ABORT: ntfs-3g could not mount Windows read-write." >&2
        echo "       Do NOT add ',norecover' here: on a dirty volume that" >&2
        echo "       skips the NTFS journal replay and the copy then fails" >&2
        echo "       or corrupts the volume. Let ntfs-3g replay it (plain rw)." >&2
        cat /tmp/ntfs.err >&2
        exit 2
    fi
fi

DST="$MNT/dbydrv/dby-batt"
mkdir -p "$DST/pkg"

cp -f /tmp/dbybatt/dby-batt.inf         "$DST/pkg/"
cp -f /tmp/dbybatt/dby-batt.sys         "$DST/pkg/"
cp -f /tmp/dbybatt/dby-batt.cat         "$DST/pkg/"
cp -f /tmp/dbybatt/dby-test-ca.cer      "$DST/pkg/"
cp -f /tmp/dbybatt/install-dby-batt.cmd "$DST/"
cp -f /tmp/dbybatt/verify-batt.cmd      "$DST/"
if [ -f /tmp/dbybatt/collect-audio-batt-diag.cmd ]; then
    cp -f /tmp/dbybatt/collect-audio-batt-diag.cmd "$DST/"
fi

sync
echo "--- staged files (sha256) ---"
cd "$DST"
sha256sum pkg/dby-batt.inf pkg/dby-batt.sys pkg/dby-batt.cat pkg/dby-test-ca.cer
sha256sum install-dby-batt.cmd verify-batt.cmd
if [ -f collect-audio-batt-diag.cmd ]; then sha256sum collect-audio-batt-diag.cmd; fi
cd /
sync
umount "$MNT"
echo "DONE: C:\\dbydrv\\dby-batt"
