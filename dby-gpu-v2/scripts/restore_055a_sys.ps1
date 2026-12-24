$adb = 'E:\platform-tools\adb.exe'
$cmds = @(
    'mkdir -p /mnt/win/dbygpu/bak_recovery_055c',
    'cp -f /mnt/win/Windows/System32/DriverStore/FileRepository/elishrgpu.inf_arm64_172db243e84e3d9e/elishrgpu.sys /mnt/win/dbygpu/bak_recovery_055c/elishrgpu_corrupt.sys',
    'cp -f /mnt/win/dbygpu/stage_055a/dbygpu.sys /mnt/win/Windows/System32/DriverStore/FileRepository/elishrgpu.inf_arm64_172db243e84e3d9e/elishrgpu.sys',
    'sync',
    'echo === OTHER COPIES ===',
    'ls -la /mnt/win/Windows/System32/drivers/elishrgpu.sys /mnt/win/Windows/System32/drivers/dbygpu.sys 2>&1',
    'echo === ALL 4 RESTORED SHA256 055A ===',
    'sha256sum /mnt/win/Windows/System32/DriverStore/FileRepository/elishrgpu.inf_arm64_172db243e84e3d9e/elishrgpu.sys /mnt/win/Windows/System32/dby_d3d11umd.dll /mnt/win/Windows/System32/dby_d3d11umd_x64.dll /mnt/win/Windows/SysWOW64/dby_d3d11umd_x86.dll',
    'echo === DEPLOY RESULT HEX ===',
    'od -An -tx1 /mnt/win/dbygpu/deploy_055c_result.txt | head -n 4',
    'echo === UNMOUNT ===',
    'sync && umount /mnt/win && echo UMOUNT_OK || echo UMOUNT_FAIL'
)
& $adb shell ($cmds -join '; ')
