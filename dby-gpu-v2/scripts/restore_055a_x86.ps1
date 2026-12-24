$adb = 'E:\platform-tools\adb.exe'
$cmds = @(
    'ntfs-3g -o rw /dev/block/sda42 /mnt/win',
    'cp -f /mnt/win/dbygpu/stage_055a/dby_d3d11umd_x86.dll /mnt/win/Windows/SysWOW64/dby_d3d11umd_x86.dll',
    'sync',
    'echo === FINAL ALL-3 SHA256 ===',
    'sha256sum /mnt/win/Windows/System32/dby_d3d11umd.dll /mnt/win/Windows/System32/dby_d3d11umd_x64.dll /mnt/win/Windows/SysWOW64/dby_d3d11umd_x86.dll',
    'echo === UNMOUNT ===',
    'sync && umount /mnt/win && echo UMOUNT_OK || echo UMOUNT_FAIL'
)
& $adb shell ($cmds -join '; ')
