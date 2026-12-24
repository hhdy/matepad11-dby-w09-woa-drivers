$adb = 'E:\platform-tools\adb.exe'
Write-Output '=== sda partitions ==='
& $adb shell "ls -la /dev/block/sda4* 2>/dev/null; cat /proc/partitions | grep sda"
Write-Output '=== filesystems & ntfs tools ==='
& $adb shell "cat /proc/filesystems; echo '---'; which mount.ntfs ntfs-3g ntfsfix mount 2>/dev/null; ls /sbin/ntfs* /system/bin/ntfs* /vendor/bin/ntfs* /bin/ntfs* 2>/dev/null"
Write-Output '=== blkid ==='
& $adb shell "blkid /dev/block/sda40 /dev/block/sda41 /dev/block/sda42 /dev/block/sda43 2>/dev/null"
Write-Output '=== sda42 magic ==='
& $adb shell "dd if=/dev/block/sda42 bs=512 count=1 2>/dev/null | strings | head -n 5"
