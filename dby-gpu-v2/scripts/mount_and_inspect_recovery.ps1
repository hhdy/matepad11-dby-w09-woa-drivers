$adb = 'E:\platform-tools\adb.exe'
$sh = @'
mkdir -p /mnt/win
ntfs-3g -o rw,remove_hiberfile /dev/block/sda42 /mnt/win 2>&1 || ntfs-3g -o rw /dev/block/sda42 /mnt/win 2>&1
echo "=== mount status ==="
mount | grep /mnt/win
echo "=== /mnt/win/dbygpu ==="
ls -la /mnt/win/dbygpu/
echo "=== stage_055a ==="
ls -la /mnt/win/dbygpu/stage_055a/ 2>/dev/null
echo "=== current UMD DLLs ==="
sha256sum /mnt/win/Windows/System32/dby_d3d11umd.dll /mnt/win/Windows/System32/dby_d3d11umd_x64.dll /mnt/win/Windows/SysWOW64/dby_d3d11umd_x86.dll 2>/dev/null
echo "=== stage_055a SHA256 ==="
sha256sum /mnt/win/dbygpu/stage_055a/dby_d3d11umd.dll /mnt/win/dbygpu/stage_055a/dby_d3d11umd_x64.dll /mnt/win/dbygpu/stage_055a/dby_d3d11umd_x86.dll 2>/dev/null
echo "=== dby_055c_stats.log ==="
cat /mnt/win/Users/Public/dby_055c_stats.log 2>/dev/null || echo "(not present)"
echo "=== dby-gpu-kmd.log head/tail ==="
head -n 3 /mnt/win/Windows/dby-gpu-kmd.log 2>/dev/null
tail -n 15 /mnt/win/Windows/dby-gpu-kmd.log 2>/dev/null
'@
$sh = $sh -replace "`r`n", "`n"
& $adb shell $sh
