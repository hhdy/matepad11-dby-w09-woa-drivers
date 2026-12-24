$adb = 'E:\platform-tools\adb.exe'
$cmds = @(
    'mkdir -p /mnt/win/dbygpu/bak_recovery_055c',
    'cp -f /mnt/win/Windows/System32/dby_d3d11umd.dll /mnt/win/dbygpu/bak_recovery_055c/dby_d3d11umd.dll',
    'cp -f /mnt/win/Windows/System32/dby_d3d11umd_x64.dll /mnt/win/dbygpu/bak_recovery_055c/dby_d3d11umd_x64.dll',
    'cp -f /mnt/win/Windows/SysWOW64/dby_d3d11umd_x86.dll /mnt/win/dbygpu/bak_recovery_055c/dby_d3d11umd_x86.dll',
    'cp -f /mnt/win/dbygpu/stage_055a/dby_d3d11umd.dll /mnt/win/Windows/System32/dby_d3d11umd.dll',
    'cp -f /mnt/win/dbygpu/stage_055a/dby_d3d11umd_x64.dll /mnt/win/Windows/System32/dby_d3d11umd_x64.dll',
    'cp -f /mnt/win/dbygpu/stage_055a/dby_d3d11umd_x86.dll /mnt/win/SysWOW64/dby_d3d11umd_x86.dll',
    'sync',
    'echo === RESTORED SHA256 ===',
    'sha256sum /mnt/win/Windows/System32/dby_d3d11umd.dll /mnt/win/Windows/System32/dby_d3d11umd_x64.dll /mnt/win/Windows/SysWOW64/dby_d3d11umd_x86.dll',
    'echo === CHECK dby_055c_stats.log ===',
    'ls -la /mnt/win/Users/Public/dby_055c_stats.log 2>&1',
    'tail -n 10 /mnt/win/Users/Public/dby_055c_stats.log 2>/dev/null',
    'echo === KMD LOG HEAD ===',
    'head -n 2 /mnt/win/Windows/dby-gpu-kmd.log 2>/dev/null',
    'echo === KMD LOG TAIL ===',
    'tail -n 12 /mnt/win/Windows/dby-gpu-kmd.log 2>/dev/null',
    'echo === UNMOUNT ===',
    'sync && umount /mnt/win && echo UMOUNT_OK || echo UMOUNT_FAIL'
)
$oneLine = $cmds -join '; '
& $adb shell $oneLine
